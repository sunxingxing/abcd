# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

import unittest
import xml.etree.ElementTree as ET
from unittest.mock import patch
from pathlib import Path

import atomic_block_execution
import guarded_store_execution
import authenticated_branch_execution
import authenticated_loads
import checked_pointer_execution
import arm64_coverage as matrix
import elf_cli


def documents():
    index = ET.Element("encodingindex")
    for _ in range(3):
        ET.SubElement(index, "tr", encname="MSR_SI_pstate", iformfile="state.xml")
    ET.SubElement(index, "tr", encname="UNALLOCATED_case")
    page = ET.fromstring("""<instructionsection type="instruction">
      <commit_id>2026-03_rel</commit_id>
      <classes><iclass><encoding name="MSR_SI_pstate">
        <docvars><docvar key="mnemonic" value="MSR"/>
          <docvar key="instr-class" value="system"/><docvar key="isa" value="A64"/>
        </docvars>
        <arch_variants><arch_variant name="revA || revB" feature="one &amp;&amp; two"/></arch_variants>
      </encoding></iclass></classes></instructionsection>""")
    alias = ET.fromstring("""<instructionsection type="alias">
      <commit_id>2026-03_rel</commit_id>
      <classes><iclass><encoding name="other_name">
        <equivalent_to><asmtemplate><a href="state.xml#MSR_SI_pstate"/></asmtemplate></equivalent_to>
      </encoding></iclass></classes></instructionsection>""")
    return [("encodingindex.xml", index), ("alias.xml", alias), ("state.xml", page)]


class Coverage(unittest.TestCase):
    def test_version_conjunction_requires_each_feature(self):
        rows = {"pair": dict(group="general", features="FEAT_D128 && FEAT_THE")}
        def validate(feature):
            def generate():
                yield feature, "pair", 1
            return matrix.version_inventory(rows, lambda word: ["pair"], [(generate, 1)])
        self.assertEqual(validate("the+d128")["words"], 1)
        for feature in ("the", "d128", "the+the+d128", "the+lse"):
            with self.assertRaisesRegex(ValueError, "wrong version feature"):
                validate(feature)

    def test_generated_version_inventory(self):
        rows = {"add": {"group": "general", "features": "unspecified"}}
        def fixtures():
            yield "base", "add w0,w0,#1", 0x11000400
            yield "base", "add w1,w0,#1", 0x11000401
        def inventory(names, count=2):
            return matrix.version_inventory(rows, lambda word: names, [(fixtures, count)])
        before = inventory(["add"])
        self.assertEqual(before["groups"], {"general": 1})
        self.assertEqual(before["words"], 2)
        self.assertEqual(rows, {"add": {"group": "general", "features": "unspecified"}})
        with patch.dict(rows, {"other": dict(rows["add"])}), self.assertRaisesRegex(
                ValueError, "missing general version fixtures"):
            inventory(["add"])
        with patch.dict(rows["add"], features="FEAT_CRC32"), self.assertRaisesRegex(
                ValueError, "wrong version feature"):
            inventory(["add"])
        for names in ([], ["add", "other"]):
            with self.assertRaises(ValueError):
                inventory(names)
        with self.assertRaises(ValueError):
            inventory(["add"], 3)
        with self.assertRaises(ValueError):
            matrix.version_inventory(rows, lambda word: ["add"], [(fixtures, 2)] * 2)
        after = inventory(["add"])
        after["forms"]["add"][0] = "different:11000400"
        def snapshot(data):
            return dict(sha256="same", forms={}, generated_version_inventory=data)
        with self.assertRaisesRegex(ValueError, "lost version fixtures"):
            matrix.check_regression(snapshot(before), snapshot(after))

    def test_profile_dependencies(self):
        for features,expected in (("FEAT_MOPS && FEAT_MTE",
                                   {"arm64+mte":"requires_mops","arm64+mops":"requires_mte"}),
                                  ("FEAT_D128 && FEAT_THE",
                                   {"arm64+the":"requires_d128","arm64+d128":"requires_the"})):
            cases = dict(matrix.profile_cases("pair",features,0))
            self.assertEqual(len(cases),6)
            for profile,reason in expected.items():
                self.assertEqual(cases[profile],reason)
        cases = dict(matrix.profile_cases("load","FEAT_LRCPC3",0))
        self.assertEqual(cases["arm64+rcpc2"],"requires_rcpc3")
        self.assertNotIn("+rcpc",matrix.combined_profile("rcpc"))
        self.assertNotIn("+ls64-",matrix.combined_profile("ls64-v"))
        self.assertNotIn("+pauth",matrix.combined_profile("pauth"))
        with self.assertRaises(ValueError):
            list(matrix.profile_cases("unknown","FEAT_missing",0))

    def test_vector_profile_boundaries(self):
        def cases(name, word, features="FEAT_AdvSIMD"):
            return dict(matrix.profile_cases(name,features,word,"advsimd"))

        for name,word,extension in (("FCVTZS_asimdshf_C",0x0f1ffc00,"fp16"),
                                    ("PMULL_asimddiff_L",0x0ee2e020,"pmull")):
            gated = cases(name,word)
            self.assertEqual(gated["arm64"],"requires_"+extension)
            self.assertEqual(gated["arm64+"+extension],"enabled")
            self.assertNotIn("+"+extension+"+",matrix.combined_profile(extension,True)+"+")
        self.assertEqual(cases("FCVTZS_asimdshf_C",0x0f3ffc00)["arm64"],"enabled")
        self.assertEqual(cases("PMULL_asimddiff_L",0x0e22e020)["arm64"],"enabled")
        for name,word in (("FCMLA_advsimd_elt",0x2f401020),("FCADD_asimdsame2_C",0x2e42e420)):
            half = cases(name,word,"FEAT_FCMA")
            self.assertEqual(half["arm64+fcma"],"requires_fp16")
            self.assertEqual(half["arm64+fp16"],"requires_fcma")
            self.assertEqual(half["arm64+fcma+fp16"],"enabled")
        pair = dict(matrix.profile_cases("pair","FEAT_FP && FEAT_LRCPC3",0,"fpsimd"))
        self.assertEqual(pair["arm64+rcpc2"],"requires_rcpc3")
        self.assertEqual(len(dict(matrix.profile_cases("base","FEAT_FP",0,"float"))),2)

    def test_profile_observations(self):
        name = "RPRFM_R_ldst_regoff"
        rows = {name:dict(group="general",features="FEAT_RPRFM",probes=[dict(word=0xf8a24838)])}
        def check(outcomes):
            with patch.object(matrix.subprocess,"run") as runner:
                runner.return_value.stdout = "\n".join(outcomes)
                matrix.check_decoder_profiles(rows,"decoder")
        observations = ["range_prefetch" if "rprfm" in p else "nop"
                        for p,_ in sorted(matrix.profile_cases(name,"FEAT_RPRFM",0xf8a24838))]
        check(observations)
        self.assertEqual(len(rows[name]["decoder_profiles"]),4)
        for bad in (observations[:-1],["nop"]*4,["range_prefetch"]*4,["requires_rprfm"]*4):
            with self.assertRaises(ValueError):
                check(bad)
        rows[name]["probes"] = []
        with self.assertRaises(ValueError):
            check([])

    def test_profile_requires_active_and_consistent_lift(self):
        rows = {"example":dict(group="general",features="unspecified",probes=[dict(word=4)])}
        with patch.object(matrix.subprocess,"run") as runner:
            for output in ("nop\nnop\n","nop\naccepted\n","accepted\nrequires_crc\n"):
                runner.return_value.stdout = output
                with self.assertRaises(ValueError):
                    matrix.check_decoder_profiles(rows,"decoder")
            runner.return_value.stdout = "accepted\naccepted\n"
            matrix.check_decoder_profiles(rows,"decoder")
        self.assertEqual(len(rows["example"]["decoder_profiles"]),2)

    def test_decoder_profile_regression(self):
        before = dict(sha256="a",forms={"op":dict(evidence={},decoder_profiles=[
            dict(profile="arm64+crc",word=1,outcome="accepted")])})
        after = dict(sha256="a",forms={"op":dict(evidence={})})
        with self.assertRaises(ValueError):
            matrix.check_regression(before,after)

    def test_conversion_observation(self):
        ret, out, init = 0xd65f03c0, 0x9e670000, 0x9e660000
        signed, floating = 0x9e780000, 0x9e620000
        self.assertEqual(elf_cli.conversion_word((signed, out, ret), True), signed)
        self.assertEqual(elf_cli.conversion_word((init, floating, ret), False), floating)
        for words, direction in (((signed, init, ret), True), ((out, floating, ret), False),
                                 ((signed | 1, out, ret), True), ((init, floating | 32, ret), False),
                                 ((signed, out | 32, ret), True), ((init, floating, 0), False)):
            with self.assertRaises(AssertionError):
                elf_cli.conversion_word(words, direction)

    def test_conversion_evidence_direction(self):
        case = dict(probe="fp0", word=0x9e780000, byte_order="le", oracle="qemu",
                    transfer="to_integer", executions=1, disabled=None,
                    runtime=self.pointer_profile("le",["v0","nzcv","fpsr"]))
        with patch.object(matrix, "PROBES", {"floating.o.le": "test"}), \
                patch.object(Path, "read_text", return_value=matrix.json.dumps([case])):
            for mnemonic in ("SCVTF", "FMOV", "FADD"):
                with self.assertRaises(ValueError):
                    matrix.link_probes({"A": {"mnemonic": mnemonic}},
                                       {"A": (0xffffffff, case["word"], ())}, Path("."))

    def test_vector_transfer_inventory(self):
        fields = ["v31","v0","v1","v2","memory64","x3_offset","x0"]
        def probe(order, i, word):
            return dict(byte_order=order, oracle="qemu", probe=str(i), word=word,
                        scope="structure_guest", executions=1, disabled=None,
                        runtime=self.pointer_profile(order, fields),
                        test="native_structure_execution_test" if order=="le"
                        else "native_structure_big_endian_test")

        rows = {}
        for name in matrix.vector_transfers():
            # Only address fields are consumed here. Opcode identity is checked at import.
            words = [0, 0xffffffff, 1024]
            if name.endswith("_regoff"):
                words = [0x46000,0x57000,0x4c000,0x4d000,0x5f000,0x5f000]
            rows[name] = dict(group="fpsimd", features="FEAT_FP",
                              probes=[probe(order,i,w) for i,w in enumerate(words)
                                      for order in ("le","be")])
        self.assertEqual(len(rows), 79)
        matrix.check_vector_transfers(rows)
        key = "LDR_BL_ldst_regoff"
        probes = rows[key]["probes"]
        for change in (dict(byte_order="le"), dict(oracle="integer_model"),
                       dict(executions=2), dict(word=0), dict(probe="other")):
            rows[key]["probes"] = probes[:-1] + [dict(probes[-1], **change)]
            with self.assertRaises(ValueError):
                matrix.check_vector_transfers(rows)
        for name in ("LDUR_Q_ldst_unscaled","LDP_D_ldstpair_pre","LDR_S_loadlit",
                     "STNP_S_ldstnapair_offs","STR_Q_ldst_regoff"):
            with self.assertRaises(ValueError):
                matrix.check_transfer_offsets(name,[0,1024])
        del rows[key]
        with self.assertRaisesRegex(ValueError, "inventory"):
            matrix.check_vector_transfers(rows)

    def test_register_execution_requires_real_probes(self):
        half = dict(group="float", features="FEAT_FP16")
        packed = dict(group="advsimd", features="FEAT_AdvSIMD")
        scalar = dict(group="float", features="FEAT_FP")
        for row in (half, packed, scalar):
            for probes in ([], [dict(oracle="integer_model")]):
                with self.assertRaisesRegex(ValueError, "missing register execution"):
                    matrix.check_register_execution({"A": dict(row, probes=probes)})
        gate = dict(oracle="qemu", disabled="requires_fp16")
        matrix.check_register_execution({"A": dict(half, probes=[gate])})
        with self.assertRaisesRegex(ValueError, "missing half precision gate"):
            matrix.check_register_execution({"A": dict(half, probes=[gate, dict(gate, disabled=None)])})

    def test_aliases_and_reserved(self):
        rows, reserved = matrix.catalog(documents())
        self.assertEqual(reserved, {"UNALLOCATED_case"})
        self.assertEqual(list(rows), ["MSR_SI_pstate"])
        row = rows["MSR_SI_pstate"]
        self.assertEqual(row["aliases"], ["other_name"])
        self.assertEqual(row["features"], "one && two")
        self.assertEqual(row["revision"], "revA || revB")
        with self.assertRaises(ValueError):
            matrix.report(rows, reserved, {"other_name": {}}, set())

    def test_inconsistent_catalog(self):
        for change in ("duplicate", "missing", "release", "target", "repeated_index"):
            docs = documents()
            if change == "duplicate":
                docs.append(docs[-1])
            elif change == "missing":
                docs.pop()
            elif change == "release":
                docs[-1][1].find("commit_id").text = "old"
            elif change == "target":
                docs[1][1].find(".//a").set("href", "wrong.xml#MSR_SI_pstate")
            else:
                docs[0][1].remove(docs[0][1][0])
            with self.subTest(change=change), self.assertRaises(ValueError):
                matrix.catalog(docs)

    def test_stage_evidence(self):
        rows, reserved = matrix.catalog(documents())
        name = "MSR_SI_pstate"
        data = matrix.report(rows, reserved, {name: {"decode": "probe"}}, {"probe"})
        self.assertEqual(rows[name]["status"], "partial")
        self.assertIn("execution", rows[name]["gaps"])
        self.assertEqual(data["groups"]["group=system"]["verified_fraction"], 0)
        matrix.report(rows, reserved, {name: {"decode": "probe"}}, set())
        self.assertEqual(rows[name]["status"], "unverified")

    def test_field_matching(self):
        group = ET.fromstring("""<iclass><regdiagram>
          <box hibit="31"><c>1</c></box>
          <box hibit="6" width="3" name="a"><c colspan="3"/></box>
          <box hibit="3" width="3" name="b"><c colspan="3"/></box>
          <box hibit="0" constraint="!= 0"><c/></box>
        </regdiagram></iclass>""")
        form = ET.fromstring("""<encoding bitdiffs="!(a == 010 &amp;&amp; b IN {00x, 101})">
          <box hibit="30"><c>0</c></box></encoding>""")
        mask, value, excluded = matrix.pattern(group, form)
        self.assertEqual((mask, value), (0xc0000000, 0x80000000))
        for word in range(128):
            conflict = any(word & m == bits for m, bits in excluded)
            self.assertEqual(conflict, not word & 1 or
                             (word >> 4 == 2 and (word >> 1) & 7 in (0, 1, 5)))

    def test_field_inequality_requires_conjunction(self):
        group = ET.fromstring("""<iclass><regdiagram>
          <box hibit="20" width="5" name="index"><c colspan="5"/></box>
          <box hibit="4" width="2" name="mode"><c colspan="2"/></box>
        </regdiagram></iclass>""")
        form = ET.Element("encoding")
        for term in ("index != 11111", "index != 11111 && mode == 01",
                     "mode == 01 && index != 11111"):
            form.set("bitdiffs", term)
            self.assertEqual(matrix.pattern(group, form)[2], ((31 << 16, 31 << 16),))
        for term in ("index != 11111 || mode == 01", "!(index != 11111)"):
            form.set("bitdiffs", term)
            self.assertFalse(matrix.pattern(group, form)[2])

    def test_no_credit_for_collision_or_missing(self):
        probes = [{"word": word, "probe": str(word), "disabled": None, "executions": 2,
                   "byte_order": "le", "oracle": "qemu"}
                  for word in (1, 2, 3)]
        patterns = {"A": (3, 1, ()), "B": (3, 1, ()), "C": (3, 2, ())}
        rows = {name: {} for name in patterns}
        with patch.object(matrix, "PROBES", {"object.le": "test"}), \
                patch.object(Path, "read_text", return_value=matrix.json.dumps(probes)):
            evidence, gaps = matrix.link_probes(rows, patterns, Path("."))
        self.assertEqual([g["candidates"] for g in gaps], [["A", "B"], []])
        self.assertEqual(evidence.keys() & patterns.keys(), {"C"})
        self.assertNotIn("feature_gate", evidence["C"])

    def test_hint_fallback_and_snapshot_scope(self):
        broad, specific = "HINT_HM_hints", "SEV_HI_hints"
        probes = [dict(word=1, probe="event", disabled=None, executions=1,
                       byte_order="le", oracle="qemu")]
        patterns = {broad: (0, 0, ()), specific: (3, 1, ())}
        rows = {name: {} for name in patterns}
        with patch.object(matrix, "PROBES", {"object.le": "test"}), patch.object(
                Path, "read_text", return_value=matrix.json.dumps(probes)):
            evidence, gaps = matrix.link_probes(rows, patterns, Path("."))
            self.assertFalse(gaps)
            self.assertNotIn(broad, evidence)
            self.assertNotIn("execution", evidence[specific])
            self.assertEqual(rows[specific]["probes"][0]["scope"], "architectural_snapshot")
            patterns["another_HI_hints"] = (3, 1, ())
            _, gaps = matrix.link_probes(rows, patterns, Path("."))
            self.assertEqual(len(gaps), 1)

    def test_reference_sequences_require_alias_and_do_not_count_as_execution(self):
        probes = [dict(word=w, probe=str(w), disabled="requires_fprcvt",
                       executions=2, byte_order="le", oracle="qemu_sequence",native_available=False)
                  for w in (31, 1023)]
        rows = {"mixed": dict(features="FEAT_FPRCVT")}
        with patch.object(matrix, "PROBES", {"mixed.o.le": "native_floating_execution_test"}), patch.object(
                Path, "read_text", return_value=matrix.json.dumps(probes)):
            evidence, gaps = matrix.link_probes(rows, {"mixed": (0, 0, ())}, Path("."))
        self.assertFalse(gaps)
        self.assertNotIn("execution", evidence["mixed"])
        self.assertEqual(rows["mixed"]["probes"][0]["scope"], "equivalent_sequence")
        references = rows["mixed"]["probes"]
        references.extend([dict(p,byte_order="be") for p in references])
        family = {str(i): rows["mixed"] for i in range(48)}
        matrix.check_mixed_conversions(family)
        for change in (dict(word=31), dict(disabled=None), dict(oracle="qemu")):
            with patch.dict(rows["mixed"]["probes"][1], change), self.assertRaises(ValueError):
                matrix.check_mixed_conversions(family)

        for p in references[2:]:
            p["native_available"] = True
        with self.assertRaises(ValueError):
            matrix.check_mixed_conversions(family)
        references.extend([dict(p,oracle="qemu",scope="mixed_conversion_guest",executions=1,
                                runtime=self.pointer_profile("be",["v31","nzcv","fpcr","fpsr"]))
                           for p in references[2:]])
        matrix.check_mixed_conversions(family)
        for change in (dict(word=31),dict(probe="missing"),dict(executions=2),
                       dict(byte_order="le"),dict(scope="equivalent_sequence"),dict(runtime={})):
            with patch.dict(references[-1],change), self.assertRaises(ValueError):
                matrix.check_mixed_conversions(family)

    def test_scalar_float_orders_require_identical_sites_and_observations(self):
        probes = [dict(word=123,probe="fp0",disabled=None,executions=6521,
                       test="native_floating_execution_test",scope="floating_guest",
                       byte_order=order,oracle="qemu",transfer="to_integer",
                       runtime=self.pointer_profile(order,["v0","nzcv","fpsr"]))
                  for order in ("le","be")]
        rows = {"conversion":dict(group="float",features="FEAT_FP",mnemonic="FCVTNS",probes=probes)}
        matrix.check_floating_orders(rows)
        for diff in (dict(word=124),dict(probe="fp1"),dict(disabled="requires_fp16"),
                     dict(executions=1),dict(transfer="from_integer"),dict(scope="bfloat_guest"),
                     dict(runtime=probes[0]["runtime"]),dict(oracle="qemu_sequence")):
            with patch.dict(probes[1],diff), self.assertRaises(ValueError):
                matrix.check_floating_orders(rows)
        for invalid in ([],probes[1:],probes[:1],probes*2):
            with patch.dict(rows["conversion"],probes=invalid), self.assertRaises(ValueError):
                matrix.check_floating_orders(rows)

    def test_bfloat_requires_both_halves_aliases_and_direct_execution(self):
        rows = {}
        for name, bases in (("BFCVT_BS_floatdp1", (0x1e634020,)),
                            ("BFCVTN_asimdmisc_4S", (0x0ea16820, 0x4ea16820))):
            probes = [dict(word=base | dst, disabled="requires_bf16", executions=8192,
                           oracle="qemu") for base in bases for dst in (0, 1)]
            rows[name] = dict(features="FEAT_BF16", probes=probes)
        for name, offsets in (("BFMLAL_asimdsame2_F_", [0x2ec2fc20]),
                              ("BFMLAL_asimdelem_F", [0x0fc2f020 + (i%4)*0x100000 + (i//4)*2048
                                                     for i in range(8)])):
            probes = [dict(word=base | top | dst, disabled="requires_bf16",
                           executions=8192, oracle="qemu") for base in offsets
                      for top in (0, 1 << 30) for dst in range(3)]
            rows[name] = dict(features="FEAT_BF16", probes=probes)
        for name, bases in (("BFDOT_asimdsame2_D", (0x2e42fc20, 0x6e42fc20)),
                            ("BFDOT_asimdelem_E", [base + lane for base in (0x0f42f020, 0x4f42f020)
                                                   for lane in (0, 0x200000, 0x800, 0x200800)]),
                            ("BFMMLA_asimdsame2_E", (0x6e42ec20,))):
            probes = [dict(word=base | dst, disabled="requires_bf16", executions=8192,
                           oracle="qemu") for base in bases for dst in range(3)]
            rows[name] = dict(features="FEAT_BF16", probes=probes)
        for row in rows.values():
            row["probes"] = [dict(p,probe=str(p["word"]),byte_order=order,
                                  test="native_vector_execution_test",scope="bfloat_guest",
                                  runtime=self.pointer_profile(order,["destination","fpsr"]))
                             for p in row["probes"] for order in ("le","be")]
        matrix.check_bfloat(rows)
        for row in rows.values():
            cases = row["probes"]
            with patch.dict(row, probes=cases[:-1]), self.assertRaises(ValueError):
                matrix.check_bfloat(rows)
            for change in (dict(disabled=None), dict(executions=4096), dict(oracle="qemu_sequence"),
                           dict(word=cases[0]["word"])):
                with patch.dict(cases[-1], change), self.assertRaises(ValueError):
                    matrix.check_bfloat(rows)

    def test_absolute_extrema_require_precisions_lengths_and_aliases(self):
        rows, patterns, probes = {}, {}, []
        for op, flag in (("FAMAX", 0), ("FAMIN", 1 << 29)):
            for suffix, mask, base, modes in (
                    ("_asimdsame_only", 0xbfa0fc00, 0x0ea0dc00, (0, 0x40000000, 0x40400000)),
                    ("_asimdsamefp16_only", 0xbfe0fc00, 0x0ec01c00, (0, 0x40000000))):
                name = op + suffix
                rows[name] = dict(features="FEAT_AdvSIMD && FEAT_FAMINMAX")
                patterns[name] = (mask, base | flag, ())
                for mode in modes:
                    for dst in (0, 1, 2):
                        word = base | mode | flag | 0x20020 | dst
                        probes.append(dict(word=word, probe=str(word), disabled="requires_faminmax",
                                           executions=512, byte_order="le", oracle="qemu_sequence"))
        with patch.object(matrix, "PROBES", {"absolute.o.le": "test"}), patch.object(
                Path, "read_text", return_value=matrix.json.dumps(probes)):
            evidence, gaps = matrix.link_probes(rows, patterns, Path("."))
        self.assertFalse(gaps)
        matrix.check_absolute_extrema(rows)
        for name, row in rows.items():
            self.assertNotIn("execution", evidence[name])
            cases = row["probes"]
            with patch.dict(row, probes=cases[:-1]), self.assertRaises(ValueError):
                matrix.check_absolute_extrema(rows)
            for change in (dict(disabled=None), dict(executions=511), dict(oracle="qemu"),
                           dict(word=cases[0]["word"]), dict(word=cases[-1]["word"] ^ 32)):
                with patch.dict(cases[-1], change), self.assertRaises(ValueError):
                    matrix.check_absolute_extrema(rows)

    def test_packed_lookup_requires_every_part_and_alias(self):
        rows, patterns, probes = {}, {}, []
        for name, base, step, parts in (("LUTI2_asimdtbl_L5", 0x4e801000, 0x2000, 4),
                                        ("LUTI2_asimdtbl_L6", 0x4ec00000, 0x1000, 8),
                                        ("LUTI4_asimdtbl_L5", 0x4e402000, 0x4000, 2),
                                        ("LUTI4_asimdtbl_L7", 0x4e401000, 0x2000, 4)):
            rows[name] = dict(features="FEAT_AdvSIMD && FEAT_LUT")
            patterns[name] = (0xffe08c00 | (step - 0x1000), base, ())
            for part in range(parts):
                for regs in (0x20020, 0x20021, 0x20022, 0x1f03e0):
                    word = base + step*part + regs
                    probes.append(dict(word=word, probe=str(word), disabled="requires_lut",
                                       executions=80, byte_order="le", oracle="qemu_sequence"))
        with patch.object(matrix, "PROBES", {"lookup.o.le": "test"}), patch.object(
                Path, "read_text", return_value=matrix.json.dumps(probes)):
            evidence, gaps = matrix.link_probes(rows, patterns, Path("."))
        self.assertFalse(gaps)
        matrix.check_packed_lookup(rows)
        for name, row in rows.items():
            self.assertNotIn("execution", evidence[name])
            cases = row["probes"]
            with patch.dict(row, probes=cases[:-1]), self.assertRaises(ValueError):
                matrix.check_packed_lookup(rows)
            for change in (dict(disabled=None), dict(oracle="qemu"), dict(word=cases[0]["word"])):
                with patch.dict(cases[-1], change), self.assertRaises(ValueError):
                    matrix.check_packed_lookup(rows)

    def test_partial_pointer_controls(self):
        compare = checked_pointer_execution.compatible_controls
        # The first leaf distinguishes bit 0, the second distinguishes bit 1.
        refs = [b"aa",b"ba",b"ab",b"bb"]
        self.assertEqual(compare(refs,b"ba"*4,[True,True],1),[1])
        self.assertEqual(compare(refs,b"bababbbb",[True,False],1),[1,3])
        self.assertEqual(compare(refs,b"abbbabbb",[False,True],1),[2,3])
        for actual in (b"baaaabbb",b"babababa",b"cacacbcb"):
            with self.assertRaises(AssertionError):
                compare(refs,actual,[True,False],1)
        with self.assertRaises(AssertionError):
            compare([b"aa",b"bb",b"cc",b"dd"],b"ab"*4,[True,True],1)

    def test_pointer_arithmetic(self):
        rows = {}
        for i,(word,asm) in enumerate(checked_pointer_execution.cases()):
            mnemonic = asm.split()[0].upper()
            key = mnemonic + ("_64A_dp_3src" if mnemonic.startswith("M") else "_64_addsub_pt")
            row = rows.setdefault(key,dict(features="FEAT_CPA",probes=[]))
            for order in ("le","be"):
                for oracle in ("integer_model","qemu_sequence"):
                    probe = dict(test="native_elf_cli_test",word=word,oracle=oracle,byte_order=order,
                                 executions=1024,controls=[0,1,2,3],disabled="requires_cpa",
                                 scope="equivalent_sequence",native_available=False,probe=f"checked{i}")
                    row["probes"].append(probe)
        matrix.check_pointer_arithmetic(rows)
        for change in (dict(word=0),dict(controls=[0,3]),dict(disabled=None),
                       dict(oracle="callback"),dict(executions=1023)):
            with patch.dict(probe,change), self.assertRaises(ValueError):
                matrix.check_pointer_arithmetic(rows)
        for row in rows.values():
            for p in row["probes"][:]:
                if p["oracle"]=="qemu_sequence" and p["byte_order"]=="be":
                    p["native_available"] = True
                    guest = dict(p,oracle="qemu",scope="pointer_arithmetic_guest",
                                 runtime=dict(environment="linux-user",cpus=["max"],matched_controls=2,
                                              version="qemu-aarch64_be version 11",nzcv_inputs=16,
                                              observed=["x0","x1","x2","x3","sp","nzcv"]))
                    row["probes"].append(guest)
        matrix.check_pointer_arithmetic(rows)
        for diff in (dict(matched_controls=0),dict(matched_controls=4),dict(nzcv_inputs=1)):
            with patch.dict(guest["runtime"],diff), self.assertRaises(ValueError):
                matrix.check_pointer_arithmetic(rows)
        add = rows["ADDPT_64_addsub_pt"]["probes"]
        removed = add.pop()
        with self.assertRaises(ValueError):
            matrix.check_pointer_arithmetic(rows)
        ref = next(p for p in add if p["probe"]==removed["probe"] and p["oracle"]=="qemu_sequence"
                   and p["byte_order"]=="be")
        ref["native_available"] = False
        matrix.check_pointer_arithmetic(rows)
        for row in rows.values():
            for p in row["probes"]:
                if p["oracle"]=="qemu":
                    del p["runtime"]["matched_controls"]
                    p["runtime"]["compatible_controls"] = [0,2]
        matrix.check_pointer_arithmetic(rows)
        for bad in ([0], [2,0], [0,0], [0,4], [1,3], [False,2]):
            with patch.dict(guest["runtime"],compatible_controls=bad), self.assertRaises(ValueError):
                matrix.check_pointer_arithmetic(rows)
        ref["native_available"] = True
        add.append(dict(removed,runtime=guest["runtime"]))
        with self.assertRaises(ValueError):
            matrix.check_pointer_arithmetic(rows)

    def test_guarded_stores(self):
        rows = {}
        for word,asm in guarded_store_execution.cases():
            name = asm.split()[0].upper()+"_64_ldst_gcs"
            row = rows.setdefault(name,dict(features="FEAT_GCS",probes=[]))
            for order in ("le","be"):
                for kind,n in (("callback",2), ("integer_model",8192)):
                    p = dict(word=word, byte_order=order, oracle=kind, executions=n, probe=str(word),
                             test="native_memory_execution_test",disabled="requires_gcs")
                    row["probes"].append(p)
                fault = dict(p,oracle="qemu",executions=1,signal="SIGSEGV",code=10,
                             scope="guarded_store_fault",runtime=dict(environment="linux-user",
                             version="qemu-aarch64"+("_be" if order=="be" else "")+" version 10",
                             cpus=["max"],observed=["fault_pc","signal","si_code","si_addr"]))
                row["probes"].append(fault)
        matrix.check_guarded_stores(rows)
        for diff in (dict(signal="SIGILL"),dict(code=1),dict(scope="host_callback"),
                     dict(runtime={}),dict(probe="wrong_site")):
            with patch.dict(fault,diff), self.assertRaises(ValueError):
                matrix.check_guarded_stores(rows)
        for diff in (dict(word=word^4096),dict(disabled=None),dict(executions=1),
                     dict(byte_order="le"),dict(oracle="qemu")):
            with patch.dict(p,diff), self.assertRaises(ValueError):
                matrix.check_guarded_stores(rows)

    def test_atomic_blocks(self):
        rows = {}
        for word,asm,kind,*_ in atomic_block_execution.cases():
            suffix = {"status":"_V","accdata":"_ACCDATA"}.get(kind,"")
            name = asm.split()[0].upper()+("_64_memop" if suffix else "_64L_memop")
            row = rows.setdefault(name,dict(features="FEAT_LS64"+suffix,probes=[]))
            for order in ("le","be"):
                for oracle,n in (("callback",3 if suffix else 2), ("integer_model",8192),
                                 ("qemu_sequence",2 if suffix else 1)):
                    p = dict(word=word, byte_order=order, oracle=oracle, probe=str(word),
                             executions=n, test="native_memory_execution_test",
                             disabled="requires_ls64"+suffix.lower())
                    if oracle=="qemu_sequence":
                        p.update(scope="block_registers_and_bytes",native_available=False,observed=["x0-x17","sp","memory64"])
                    row["probes"].append(p)
        matrix.check_atomic_blocks(rows)
        self.assertEqual(matrix.general_runtime_class(row["probes"]),"extension_unavailable")
        with patch.dict(p,native_available=True):
            matrix.check_atomic_blocks(rows)
            self.assertEqual(matrix.general_runtime_class(row["probes"]),"qemu_sequence")
        for diff in (dict(native_available=0),dict(native_available=None),dict(word=word|1),dict(disabled="requires_ls64"),dict(executions=1),
                     dict(observed=["x0-x17","memory64"]),dict(scope="block_transfer_routing"),
                     dict(runtime={}),dict(probe="wrong"),
                     dict(byte_order="le"),dict(oracle="qemu")):
            with patch.dict(p,diff), self.assertRaises(ValueError):
                matrix.check_atomic_blocks(rows)
        del rows["LD64B_64L_memop"]
        with self.assertRaises(ValueError):
            matrix.check_atomic_blocks(rows)

    def test_tag_transfers(self):
        rows = {}
        for mnemonic, forms in (
                ("IRG", ["64I_dp_2src"]), ("LDG", ["64Loffset_ldsttags"]),
                ("STGP", ["64_ldstpair_"+mode for mode in ("off","pre","post")]),
                *((op, ["64S"+mode+"_ldsttags" for mode in ("offset","pre","post")])
                  for op in ("STG","STZG","ST2G","STZ2G")),
                *((op, ["64bulk_ldsttags"]) for op in ("LDGM","STGM","STZGM"))):
            block = mnemonic.endswith("M")
            for form in forms:
                probes = [dict(word=1, byte_order=order, oracle="callback",
                               executions=1 if mnemonic=="IRG" else 2,
                               test="native_memory_execution_test",
                               disabled="requires_mte2" if block else "requires_mte")
                          for order in ("le","be")]
                if block:
                    zero = mnemonic=="STZGM"
                    words = (0x3f,0x3e0) if zero else (0x20,0x3ff)
                    probes = [dict(word=w, byte_order=b, oracle=k, executions=n, probe=str(w),
                                   test="native_memory_execution_test", disabled="requires_mte2")
                              for w in words for b in ("be","le")
                              for k,n in (("callback",2),("integer_model",1152 if zero else 656))]
                    probes.extend(dict(p,oracle="qemu",executions=1,scope="tag_block_fault",
                                       signal="SIGILL",code=1,runtime=dict(environment="linux-user",
                                       version="qemu-aarch64"+("_be" if p["byte_order"]=="be" else "")+" version 10",
                                       cpus=["max"],observed=["fault_pc","signal","si_code","si_addr"]))
                                  for p in probes[:] if p["oracle"]=="callback")
                else:
                    probes.extend(dict(word=1, byte_order=order, oracle="qemu", executions=2,
                                       test="native_memory_execution_test", disabled=None,
                                       runtime=dict(environment="linux-user", cpus=["max"],
                                                    version=("qemu-aarch64_be" if order=="be" else "qemu-aarch64")+" version 10",
                                                    observed=["x0","x1","x2","sp","allocation_tags4","memory64"]),
                                       scope="user_allocation_tags_data_registers")
                                  for order in ("le","be"))
                rows[mnemonic+"_"+form] = dict(features="FEAT_MTE2" if block else "FEAT_MTE",
                                                probes=probes)
        matrix.check_tag_transfers(rows)
        for diff in (dict(byte_order="le"), dict(disabled="requires_mte"),
                     dict(oracle="qemu"), dict(word=2), dict(executions=1)):
            with patch.dict(probes[1],diff), self.assertRaises(ValueError):
                matrix.check_tag_transfers(rows)
        guest = rows["LDG_64Loffset_ldsttags"]["probes"][-1]
        for diff in (dict(observed=["x0","x1","x2","sp","memory64"]),dict(cpus=["cortex-a53"])):
            with patch.dict(guest["runtime"],diff), self.assertRaises(ValueError):
                matrix.check_tag_transfers(rows)
        fault = rows["LDGM_64bulk_ldsttags"]["probes"][-1]
        for diff in (dict(signal="SIGSEGV"),dict(code=10),dict(scope="guarded_store_fault"),
                     dict(runtime={}),dict(probe="wrong"),dict(byte_order="be"),dict(word=0x20)):
            with patch.dict(fault,diff), self.assertRaises(ValueError):
                matrix.check_tag_transfers(rows)
        zero = rows["STZGM_64bulk_ldsttags"]
        with patch.dict(zero, probes=zero["probes"][:4]), self.assertRaises(ValueError):
            matrix.check_tag_transfers(rows)
        pair = rows["STGP_64_ldstpair_pre"]
        for diff in (dict(byte_order="le"),dict(scope="host_callback"),dict(executions=1),
                     dict(disabled="requires_mte"),dict(word=2),dict(oracle="callback")):
            with patch.dict(pair["probes"][-1],diff), self.assertRaises(ValueError):
                matrix.check_tag_transfers(rows)
        with patch.dict(pair, probes=pair["probes"][:2]), self.assertRaises(ValueError):
            matrix.check_tag_transfers(rows)
        del rows["STGP_64_ldstpair_pre"]
        with self.assertRaises(ValueError):
            matrix.check_tag_transfers(rows)

    def test_vector_transform_operands(self):
        import vector_transform
        rows = {}
        for feature,name,types,_ in vector_transform.forms():
            row = dict(features="FEAT_"+feature.upper(),group="advsimd",mnemonic=name.upper(),probes=[])
            rows[name] = row
            for lane in range(4 if types.endswith("i") else 1):
                for mask in range(1 << (len(types)-1)):
                    if mask.bit_count() > 1 and mask != (1 << (len(types)-1))-1:
                        continue
                    word = lane << 12
                    for i,pos in enumerate((5,16,10)[:len(types)-1]):
                        if not mask & (1 << i):
                            word |= (i+1) << pos
                    row["probes"].append(dict(word=word,test="native_vector_execution_test",
                                              oracle="qemu",scope="vector_intrinsic",
                                              executions=64,disabled="requires_"+feature))
        matrix.check_vector_transforms(rows)
        for name in ("sm3tt2a","sha1h","sm3ss1","sm4ekey"):
            probes = rows[name]["probes"]
            for diff in (dict(word=probes[0]["word"]),dict(disabled=None),dict(oracle="callback")):
                with patch.dict(probes[-1],diff), self.assertRaises(ValueError):
                    matrix.check_vector_transforms(rows)
        del rows["aese"]
        with self.assertRaises(ValueError):
            matrix.check_vector_transforms(rows)

    def test_float8_products(self):
        import float8_products
        rows = {}
        for w,asm,feature,_,_,_,idx,*_ in float8_products.forms():
            name = asm.split()[0]+("_asimdelem_" if idx is not None else "_vec_")+feature
            row = rows.setdefault(name,dict(features="FEAT_"+feature.upper(),group="advsimd",probes=[]))
            p = dict(word=w,test="native_vector_execution_test",disabled="requires_"+feature,
                     oracle="numeric_model",executions=64)
            row["probes"].append(p)
        matrix.check_float8_products(rows)
        for change in (dict(word=w^32),dict(oracle="qemu"),dict(disabled=None),dict(executions=0)):
            with patch.dict(p,change), self.assertRaises(ValueError):
                matrix.check_float8_products(rows)
        rows["fdot_asimdelem_fp8dot2"]["probes"].pop()
        with self.assertRaises(ValueError):
            matrix.check_float8_products(rows)

    def test_float8(self):
        import float8_execution
        rows = {}
        for word,asm,action,size,_,_ in float8_execution.forms():
            if action == "wide":
                name = asm.split()[0].upper().removesuffix("2")+"_asimdmisc_V"
            elif action == "narrow":
                name = "FCVTN_asimdsame2_"+("D" if size==16 else "H")
            else:
                name = "FSCALE_asimdsame"+("fp16" if size==16 else "")+"_only"
            row = rows.setdefault(name,dict(features="FEAT_FP8",group="advsimd",probes=[]))
            probe = dict(word=word,test="native_vector_execution_test",disabled="requires_fp8",
                         oracle="numeric_model",executions=256)
            row["probes"].append(probe)
        matrix.check_float8(rows)
        for change in (dict(word=0),dict(oracle="qemu"),dict(disabled=None),dict(executions=1)):
            with patch.dict(probe,change), self.assertRaises(ValueError):
                matrix.check_float8(rows)
        row["probes"].pop()
        with self.assertRaises(ValueError):
            matrix.check_float8(rows)

    def control_profile(self, order):
        return self.pointer_profile(order,["x0","x7","x9","x16","x17","x29","x30","sp",
                                           "destination","link"])

    def test_authenticated_branches(self):
        rows = {}
        for word,asm,*_ in authenticated_branch_execution.cases():
            op = asm.split()[0].upper()
            name = op+("_64_branch_reg" if op.endswith("Z") else "_64P_branch_reg")
            row = rows.setdefault(name,dict(features="FEAT_PAuth",probes=[]))
            probe = dict(test="native_call_execution_test",oracle="callback",
                         executions=6,word=word,disabled="requires_pauth",images=["fixed","rebased"])
            for order in ("le","be"):
                probe = dict(probe,byte_order=order,probe=asm)
                guest = dict(probe,oracle="qemu",executions=16,disabled=None,scope="branch_guest",
                             runtime=self.control_profile(order))
                row["probes"].extend([probe,guest])
        matrix.check_authenticated_branches(rows)
        for diff in (dict(images=["fixed"]),dict(executions=8),dict(probe="other"),dict(runtime={})):
            with patch.dict(guest,diff), self.assertRaises(ValueError):
                matrix.check_authenticated_branches(rows)
        for diff in (dict(word=word^1024),dict(disabled=None),dict(images=["fixed"]),
                     dict(executions=3),dict(oracle="qemu")):
            with patch.dict(probe,diff), self.assertRaises(ValueError):
                matrix.check_authenticated_branches(rows)
        rows["BRAA_64P_branch_reg"]["probes"].pop()
        with self.assertRaises(ValueError):
            matrix.check_authenticated_branches(rows)

    @staticmethod
    def base_profile(order, fields):
        emulator = "qemu-aarch64_be" if order=="be" else "qemu-aarch64"
        return dict(environment="linux-user",version=emulator+" version 10",
                    cpus=["cortex-a53","max"],observed=fields)

    def test_synchronous_trap_sites(self):
        rows = {}
        for name, signal, sites in (
                ("UDF_only_perm_undef","SIGILL",[("stop+0",0),("choose+4",65535)]),
                ("BRK_EX_exception","SIGTRAP",[("breakpoint_stop+0",0xd4224680),
                                               ("breakpoint_choose+4",0xd43fffe0)])):
            probes = [dict(test="native_call_execution_test",probe=site,word=word,oracle="qemu",
                           signal=signal,scope="synchronous_trap",byte_order=order,disabled=None,
                           runtime=self.base_profile(order,["fault_pc","signal"]),executions=1)
                      for order in ("le","be") for site,word in sites]
            rows[name] = dict(probes=probes)
        matrix.check_synchronous_traps(rows)
        for diff in (dict(word=0),dict(signal="SIGILL"),dict(byte_order="le"),dict(executions=2),
                     dict(probe="breakpoint_stop+0"),dict(runtime={})):
            with patch.dict(probes[-1],diff), self.assertRaises(ValueError):
                matrix.check_synchronous_traps(rows)

    def test_prefetch_request_evidence(self):
        import prefetch_execution
        rows = {}
        names = dict(imm="PRFM_P_ldst_pos", signed="PRFUM_P_ldst_unscaled", pc="PRFM_P_loadlit",
                     index="PRFM_P_ldst_regoff", range="RPRFM_R_ldst_regoff")
        for word,kind,op,*_ in prefetch_execution.cases():
            probes = rows.setdefault(names[kind],dict(probes=[]))["probes"]
            for order in ("le","be"):
                p = dict(test="native_memory_execution_test", executions=32, oracle="integer_model",
                         scope="prefetch_request", disabled=None, word=word, byte_order=order, probe=str(op))
                runtime = self.base_profile(order,["x1","x2","sp","nzcv"])
                runtime["nzcv_inputs"] = 16
                guest = dict(p,oracle="qemu",executions=16,scope="preserved_hint_state",runtime=runtime)
                probes.extend([p,guest])
        matrix.check_prefetch(rows)
        for diff in (dict(runtime={}),dict(probe="wrong"),dict(executions=1)):
            with patch.dict(guest,diff), self.assertRaises(ValueError):
                matrix.check_prefetch(rows)
        for diff in (dict(word=word^1), dict(oracle="qemu"), dict(scope="host_callback"),
                     dict(executions=16),dict(byte_order="le")):
            with patch.dict(p,diff), self.assertRaises(ValueError):
                matrix.check_prefetch(rows)
        del probes[-2:]
        with self.assertRaises(ValueError):
            matrix.check_prefetch(rows)

    def return_faults(self,word,site,gate=None):
        return [dict(word=word,probe=site,byte_order=order,executions=1,oracle="qemu",
                     scope="exception_return_fault",test="native_call_execution_test",disabled=gate,
                     signal="SIGILL",code=1,bypass_exit=42,
                     runtime=self.base_profile(order,["bypass_exit","fault_pc","signal","si_code","si_addr"]))
                for order in ("le","be")]

    def test_exception_returns(self):
        rows = {}
        for i,key in enumerate("AB"):
            probe = dict(word=0xd69f0bff | i << 10, oracle="callback", executions=2,
                         test="native_call_execution_test", disabled="requires_pauth")
            site = "transfer"+key.lower()+"+4"
            probe.update(byte_order="le",scope="host_callback",probe=site)
            model = dict(probe, oracle="integer_model", scope="exception_return_routing", executions=4096)
            faults = self.return_faults(probe["word"],site,"requires_pauth")
            rows["ERETA"+key+"_64E_branch_reg"] = dict(features="FEAT_PAuth",
                probes=[probe,model,dict(probe,byte_order="be"),dict(model,byte_order="be"),*faults])
        matrix.check_exception_returns(rows)
        for diff in (dict(signal="SIGSEGV"),dict(code=2),dict(bypass_exit=0),dict(probe="transferb+8"),
                     dict(byte_order="le"),dict(runtime={}),dict(scope="exception_return_routing")):
            with patch.dict(faults[-1],diff), self.assertRaises(ValueError):
                matrix.check_exception_returns(rows)
        for diff in (dict(scope="host_callback"), dict(byte_order="be"), dict(executions=2)):
            with patch.dict(model,diff), self.assertRaises(ValueError):
                matrix.check_exception_returns(rows)
        for diff in (dict(word=0xd69f0bff), dict(disabled=None), dict(oracle="qemu")):
            with patch.dict(probe, diff), self.assertRaises(ValueError):
                matrix.check_exception_returns(rows)

    @staticmethod
    def add_dual_models(probes, count):
        for i,p in enumerate(probes):
            p.setdefault("probe",i)
            p.setdefault("word",123)
            p["byte_order"] = "le"
        probes += [dict(p,byte_order="be") for p in probes]
        probes += [dict(p,oracle="integer_model",scope="dual_modifier_control",executions=count,
                        native_available=False)
                   for p in probes]

    def test_dual_modifier_requires_independent_order_pairs(self):
        probes = [dict(test="native_call_execution_test",oracle="callback",disabled="requires_pauth_lr")]
        self.add_dual_models(probes,256)
        def check(items):
            return matrix.dual_callbacks("AUTIASPPCR",dict(probes=items))
        self.assertEqual(len(check(probes)),2)
        self.assertEqual(matrix.general_runtime_class(probes),"extension_unavailable")
        for items in (probes[::2],probes[1::2],probes*2,probes[:-1]):
            with self.assertRaises(ValueError):
                check(items)
        for diff in (dict(native_available=0),dict(byte_order="le"),dict(runtime={}),dict(word=124)):
            with patch.dict(probes[-1],diff), self.assertRaises(ValueError):
                check(probes)
        with patch.dict(probes[1],runtime={}), self.assertRaises(ValueError):
            check(probes)
        for p in probes[2:]:
            p["native_available"] = True
        self.assertEqual(matrix.general_runtime_class(probes),"integer_model")

    def test_system_access_evidence(self):
        import system_access
        names = ("MRRS_RS_systemmovepr","MSRR_SR_systemmovepr","SYS_CR_systeminstrs",
                 "SYSL_RC_systeminstrs","SYSP_CR_syspairinstrs","MSR_SI_pstate")
        rows = {name:dict(group="system",probes=[]) for name in names}
        for word,kind,_,_,gate in system_access.forms():
            rows[names[kind-1]]["probes"].append(dict(
                word=word,test="native_call_execution_test",scope="system_access",
                oracle="callback",byte_order="le",executions=2,
                disabled="requires_"+gate if gate else None))
        matrix.check_system_access(rows)
        for row in rows.values():
            first,last = row["probes"][0],row["probes"][-1]
            for diff in (dict(word=first["word"]),dict(executions=1),dict(oracle="qemu"),
                         dict(disabled="requires_other")):
                with patch.dict(last,diff), self.assertRaises(ValueError):
                    matrix.check_system_access(rows)

    def test_environment_evidence(self):
        rows = {}
        for name,base in (("SVC_EX",0xd4000001),("HVC_EX",0xd4000002),("SMC_EX",0xd4000003),
                          ("HLT_EX",0xd4400000),("DCPS1_DC",0xd4a00001),
                          ("DCPS2_DC",0xd4a00002),("DCPS3_DC",0xd4a00003)):
            probes = [dict(test="native_call_execution_test",word=base|(i<<5),byte_order="le",
                           executions=2,scope="environment_callback",oracle="callback",disabled=None)
                      for i in (0,1,32768,65535)]
            rows[name+"_exception"] = dict(group="system",probes=probes)
        for name,values in (("CHKFEAT_HF",[40]),
                            ("HINT_HM",[9,11,13,15,21,23,33,35,37,*range(41,48),*range(53,128)])):
            probes = [dict(test="native_call_execution_test",word=0xd503201f|(i<<5),byte_order="le",
                           executions=32,scope="hint_registers",oracle="integer_model",
                           disabled="requires_chk" if i==40 else None) for i in values]
            rows[name+"_hints"] = dict(group="system",probes=probes)
        matrix.check_environment(rows)
        for name in ("HINT_HM_hints","SVC_EX_exception","CHKFEAT_HF_hints"):
            p = rows[name]["probes"][0]
            for change in (dict(oracle="qemu"),dict(word=0xd503201f),dict(executions=0)):
                with patch.dict(p,change), self.assertRaises(ValueError):
                    matrix.check_environment(rows)

    def test_memory_runtime_requires_both_orders_and_actual_gate(self):
        def probe(order):
            emulator = "qemu-aarch64_be" if order=="be" else "qemu-aarch64"
            runtime = dict(environment="linux-user", version=emulator+" version 10",
                           cpus=["max"], observed=["x0","x1","x2","x3_delta","x8","x9","sp","memory48"])
            return dict(test="native_memory_execution_test", oracle="qemu", probe="transfer1",
                        word=0xc8a07c61, byte_order=order, executions=2, disabled="requires_lse",
                        runtime=runtime)
        le,be = probe("le"),probe("be")
        row = dict(features="FEAT_LSE", group="general", probes=[le,be])
        rows = {"CAS_C64_comswap":row}
        matrix.check_memory_runtime(rows)
        for change in (dict(word=0), dict(disabled=None), dict(executions=1)):
            with patch.dict(be, change), self.assertRaises(ValueError):
                matrix.check_memory_runtime(rows)
        for change in (dict(cpus=["cortex-a53","max"]), dict(observed=["x0","x1"])):
            with patch.dict(be["runtime"], change), self.assertRaises(ValueError):
                matrix.check_memory_runtime(rows)
        for probes in ([le], []):
            with patch.dict(row, probes=probes), self.assertRaises(ValueError):
                matrix.check_memory_runtime(rows)

    def test_linked_runtime_requires_identical_sites_and_cpu_profiles(self):
        rows = {}
        for name,sites in matrix.LINKED_SITES.items():
            fields = (["x0-x7","next_pc"] if name.endswith(("_loadlit","_pcreladdr")) else
                      ["x0","x1","x2","x19","x29","x30","sp","stack128","next_pc"])
            probes = []
            for order in ("le","be"):
                emulator = "qemu-aarch64_be" if order=="be" else "qemu-aarch64"
                runtime = dict(environment="linux-user", version=emulator+" version 10",
                               cpus=["cortex-a53","max"], observed=fields)
                for word,site in enumerate(sorted(sites)):
                    probes.append(dict(test=matrix.PROBES["pc.le" if site.startswith("probe+") else "calls0.le"],
                                       probe=site, word=word,
                                       byte_order=order, executions=1, oracle="qemu",
                                       runtime=runtime, disabled=None))
            rows[name] = dict(features="unspecified",probes=probes)
        matrix.check_linked_runtime(rows)
        branch = rows["BLR_64_branch_reg"]["probes"][-1]
        for change in (dict(word=9),dict(probe="outer+72"),dict(executions=0),dict(byte_order="le")):
            with patch.dict(branch,change), self.assertRaises(ValueError):
                matrix.check_linked_runtime(rows)
        for change in (dict(cpus=["max"]),dict(observed=["x0","x1"])):
            with patch.dict(branch["runtime"],change), self.assertRaises(ValueError):
                matrix.check_linked_runtime(rows)

    def test_compare_branch_evidence_is_paired_and_not_native(self):
        probes = [dict(test="native_elf_cli_test",byte_order=order,oracle=oracle,
                       word=123,probe="direct0",executions=1024,disabled="requires_cmpbr",
                       scope="equivalent_sequence",nzcv_inputs=16,native_available=False)
                  for order in ("le","be") for oracle in ("integer_model","qemu_sequence")]
        check = matrix.check_compare_branch_probes
        self.assertEqual(check("sample", probes), {"direct0"})
        for change in (dict(oracle="qemu"),dict(nzcv_inputs=1),dict(word=124),
                       dict(probe="direct1"),dict(runtime={}),dict(executions=1023)):
            with patch.dict(probes[-1],change), self.assertRaises(ValueError):
                check("sample",probes)
        for invalid in (probes[:2], probes+probes[:1]):
            with self.assertRaises(ValueError):
                check("sample",invalid)

        # A successful probe requires a complete guest differential for
        # that byte order only. The other emulator can be an older release.
        probes[-1]["native_available"] = True
        with self.assertRaises(ValueError):
            check("sample", probes)
        guest = dict(probes[-1],oracle="qemu",scope="compare_branch_guest",
                     runtime=dict(environment="linux-user",version="qemu-aarch64_be version 11",
                                  cpus=["max"],nzcv_inputs=16,observed=["x0","x1","nzcv"]))
        probes.append(guest)
        self.assertEqual(check("sample",probes),{"direct0"})
        for diff in (dict(word=124),dict(probe="other"),dict(byte_order="le"),
                     dict(executions=2048),dict(scope="equivalent_sequence")):
            with patch.dict(guest,diff), self.assertRaises(ValueError):
                check("sample",probes)
        for diff in (dict(nzcv_inputs=1),dict(observed=["x0","x1"]),dict(cpus=["cortex-a53"])):
            with patch.dict(guest["runtime"],diff), self.assertRaises(ValueError):
                check("sample",probes)

    def test_integer_runtime_requires_paired_guest_profiles(self):
        key = "ADD_64_addsub_imm"
        test = "native_elf_cli_test"
        def probe(order):
            emulator = "qemu-aarch64_be" if order=="be" else "qemu-aarch64"
            runtime = dict(environment="linux-user",version=emulator+" version 10",
                           cpus=["cortex-a53","max"],nzcv_inputs=16,observed=["x0","x1","nzcv","sp"])
            return dict(test=test,oracle="qemu",probe="probe1",word=0x91000420,
                        byte_order=order,executions=256,disabled=None,runtime=runtime)
        le,be = probe("le"),probe("be")
        rows = {key:dict(features="unspecified",group="general",revision="unspecified",
                         probes=[le,be])}
        evidence = {key:dict(effects=matrix.INTEGER_EFFECT_TEST,execution=test)}
        matrix.check_integer_runtime(rows,evidence)
        result = matrix.report(rows,[],evidence,{test,matrix.INTEGER_EFFECT_TEST})
        self.assertIn("runtime_state",rows[key]["gaps"])
        for cpu in ("max","cortex-a53"):
            for order in ("le","be"):
                field = f"observed/linux-user/{cpu}/{order}"
                self.assertEqual(result["groups"]["group=general"][field],1)
        for change in (dict(cpus=["max"]),dict(nzcv_inputs=15),dict(environment="system"),
                       dict(observed=["x0","x1","nzcv"]),dict(version="unknown")):
            with patch.dict(be["runtime"],change), self.assertRaises(ValueError):
                matrix.check_integer_runtime(rows,evidence)
        with patch.dict(le, case_id="a"*64), patch.dict(be, case_id="a"*64, probe="probe2"):
            matrix.check_integer_runtime(rows,evidence)
            with patch.dict(be, case_id="b"*64), self.assertRaises(ValueError):
                matrix.check_integer_runtime(rows,evidence)
        with patch.dict(be["runtime"], version="qemu-aarch64_be version 11"), self.assertRaises(ValueError):
            matrix.check_integer_runtime(rows,evidence)
        for change in (dict(word=0),dict(oracle="integer_model"),dict(executions=512)):
            with patch.dict(be,change), self.assertRaises(ValueError):
                matrix.check_integer_runtime(rows,evidence)
        with patch.dict(rows[key],probes=[le]), self.assertRaises(ValueError):
            matrix.check_integer_runtime(rows,evidence)
        reduced = probe("be")
        reduced["runtime"]["cpus"] = ["max"]
        current = dict(result,forms={key:dict(rows[key],probes=[le,reduced])})
        with self.assertRaises(ValueError):
            matrix.check_regression(result,current)

    def test_recovery_rejections_are_scoped_to_form_and_stage(self):
        key = "BL_only_branch_imm"
        probe = dict(oracle="qemu",executions=1)
        rows = {key:dict(group="general",features="unspecified",mnemonic="BL",probes=[probe])}
        lookup = matrix.encoding_index({key:(0xfc000000,0x94000000,())})
        lines = [f"{0x94000003} {reason}" for reason in
                 ("unresolved_call_target","invalid_call_fixup")]
        def check(cases):
            evidence = {key:{}}
            matrix.check_recovery_boundaries(rows,evidence,lookup,cases)
            return evidence[key]
        for bad in (lines[:1],lines*2,[lines[0],"0 invalid_call_fixup"],
                    [lines[0],f"{0x94000003} external_target"]):
            with self.assertRaises(ValueError):
                check(bad)
        with patch.dict(probe,oracle="callback"), self.assertRaises(ValueError):
            check(lines)
        stages = check(lines)
        self.assertEqual(stages, {"negative":matrix.RECOVERY_BOUNDARY_TEST})
        checks = rows[key]["recovery_checks"]
        self.assertEqual([p["stage"] for p in checks],["control","control"])
        def report(records):
            return dict(sha256="same",forms={key:dict(evidence=stages,recovery_checks=records)})
        with self.assertRaises(ValueError):
            matrix.check_regression(report(checks),report(checks[:1]))

    def test_integer_effects_preserve_control_and_stack_variants(self):
        branch, add, narrow = "BC_only_condbranch", "ADD_64_addsub_imm", "ADD_32_addsub_imm"
        def fixture(feature,disabled):
            return dict(group="general",features=feature,
                        probes=[dict(oracle="qemu",executions=1,disabled=disabled)])
        rows = {branch:fixture("FEAT_HBC","requires_hbc"),add:fixture("unspecified",None)}
        rows[narrow] = fixture("unspecified", None)
        lookup = matrix.encoding_index({branch:(0xff000010,0x54000010,()),
                                        narrow:(0xff800000,0x11000000,()),
                                        add:(0xff800000,0x91000000,())})
        lines = [f"{0x54000010 | cond} requires_hbc 0" for cond in (0,14,15)]
        for base in (0x11000000, 0x91000000):
            lines += [f"{base | regs} - 0" for regs in (0,31,1023)]
        def validate(cases):
            evidence = {key: {} for key in rows}
            matrix.check_integer_effects(rows,evidence,lookup,cases)
            return evidence
        evidence = validate(lines)
        self.assertIn("negative",evidence[branch])
        self.assertNotIn("negative",evidence[add])
        for i in range(len(lines)):
            with self.assertRaises(ValueError):
                validate(lines[:i]+lines[i+1:])
        for extra in (lines[0], "1 - 0", lines[0].replace("requires_hbc","-")):
            with self.assertRaises(ValueError):
                validate([extra]+lines[1:] if extra!=lines[0] else lines+[extra])
        with patch.dict(rows[branch]["probes"][0],oracle="callback"), self.assertRaises(ValueError):
            validate(lines)

    def test_scalar_effects_need_independent_execution_and_exact_form(self):
        key = "LDAPRB_32L_memop"
        probe = dict(test="native_memory_execution_test",oracle="qemu",executions=1)
        rows = {key:dict(group="general",features="FEAT_LRCPC",probes=[probe])}
        lookup = matrix.encoding_index({key:(0xfffffc00,0x38bfc000,())})
        evidence = {key:{}}
        word = 0x38bfc020
        matrix.check_scalar_access(rows,evidence,lookup,[word])
        self.assertEqual(set(evidence[key]),{"negative","effects","feature_gate"})
        for words in ([],[word,word+1],[word ^ 1024],[word | 1 << 32]):
            with self.assertRaises(ValueError):
                matrix.check_scalar_access(rows,{key:{}},lookup,words)
        for change in (dict(oracle="callback"),dict(executions=0),dict(test="other")):
            with patch.dict(probe,change), self.assertRaises(ValueError):
                matrix.check_scalar_access(rows,{key:{}},lookup,[word])

    def test_lse_requires_distinct_execution_and_disabled_profile(self):
        rows = {i:dict(group="general",features="FEAT_LSE",probes=[
                    dict(word=word|0x10062,test="native_memory_execution_test",
                         oracle="qemu",disabled="requires_lse",executions=1)])
                for i,word in enumerate(matrix.lse_selectors())}
        self.assertEqual(len(rows),168)
        evidence = {i:{} for i in rows}
        matrix.check_lse(rows,evidence)
        self.assertTrue(all(e["effects"]==e["negative"]=="native_arm64_test"
                            for e in evidence.values()))
        for change in (dict(word=rows[1]["probes"][0]["word"]),dict(oracle="callback"),
                       dict(disabled=None),dict(executions=0)):
            with patch.dict(rows[0]["probes"][0],change), self.assertRaises(ValueError):
                matrix.check_lse(rows,evidence)

    def test_pointer_hint_evidence(self):
        import pointer_hints
        rows = {}
        for (word,asm),count in zip(pointer_hints.forms(),[4,4,4,4,10,6,4,4,2,32],strict=True):
            base = dict(word=word,byte_order="le",test="native_call_execution_test")
            probes = [dict(base,oracle="callback",scope="pointer_hint_callback",executions=count,
                           disabled="requires_pauth_lr" if asm=="pacm" else "requires_pauth")]
            if asm!="pacm":
                probes.extend(dict(base,oracle="qemu",scope="pointer_hint_guest",
                                   executions=32,disabled=None)
                              for _ in range(2 if asm=="paciaz" else 1))
            rows[asm.upper()+"_HI_hints"] = dict(probes=probes)
        matrix.check_pointer_hints(rows)
        for row in rows.values():
            for p in row["probes"]:
                for change in (dict(word=0xd503201f),dict(executions=0),dict(scope="other")):
                    with patch.dict(p,change), self.assertRaises(ValueError):
                        matrix.check_pointer_hints(rows)

    def test_system_controls(self):
        import system_controls
        rows = {}
        for word,_,_,gate in system_controls.forms():
            name = max((n for n,(base,g) in matrix.SYSTEM_CONTROLS.items()
                        if gate==g and base<=word),key=lambda n:matrix.SYSTEM_CONTROLS[n][0])
            probes = rows.setdefault(name,dict(group="system",probes=[]))["probes"]
            probe = dict(word=word,test="native_call_execution_test",byte_order="le",
                         oracle="callback",scope="host_callback",executions=2,
                         disabled="requires_"+gate if gate else None)
            probes.append(probe)
            if name=="ERET_64E_branch_reg":
                probes.append(dict(probe,oracle="integer_model",scope="exception_return_routing",
                                   executions=2048))
        for i,name in enumerate(("ERET_64E_branch_reg","DRPS_64E_branch_reg")):
            probes = rows[name]["probes"]
            probes[:0] = self.return_faults(probes[0]["word"],f"control{i}+4")
        matrix.check_system_controls(rows)
        with patch.dict(probes[0],probe="control0+4"), self.assertRaises(ValueError):
            matrix.check_system_controls(rows)
        for name in ("ERET_64E_branch_reg","BTI_HB_hints","DSB_BOn_barriers","WFE_HI_hints"):
            probe = rows[name]["probes"][-1]
            for change in (dict(word=0),dict(executions=1),dict(oracle="qemu")):
                with patch.dict(probe,change), self.assertRaises(ValueError):
                    matrix.check_system_controls(rows)

    def test_register_link_sites(self):
        rows = {}
        for key in "AB":
            for name, shift in (("AUTI"+key+"SPPCR_64LRR_dp_1src",5),
                                ("RETA"+key+"SPPCR_64M_branch_reg",0)):
                probes = [dict(test="native_call_execution_test", oracle="callback",
                               executions=6, disabled="requires_pauth_lr", word=reg << shift)
                          for reg in (7,16)]
                self.add_dual_models(probes,256)
                rows[name] = dict(features="FEAT_PAuth_LR", probes=probes)
        matrix.check_register_link_sites(rows)
        for diff in (dict(executions=320), dict(scope="host_callback"), dict(probe=0)):
            with patch.dict(probes[-1], diff), self.assertRaises(ValueError):
                matrix.check_register_link_sites(rows)
        for diff in (dict(word=7), dict(disabled=None), dict(oracle="qemu")):
            with patch.dict(probes[1], diff), self.assertRaises(ValueError):
                matrix.check_register_link_sites(rows)

    def test_link_probes_need_distinct_sequences(self):
        rows = {}
        for key in "AB":
            for name in ("PACI"+key+"SP_HI_hints", "AUTI"+key+"SP_HI_hints",
                         "RETA"+key+"_64E_branch_reg", "PACI"+key+"SPPC_64LR_dp_1src",
                         "PACNBI"+key+"SPPC_64LR_dp_1src", "AUTI"+key+"SPPC_only_dp_1src_imm",
                         "RETA"+key+"SPPC_only_miscbranch"):
                pc = "SPPC" in name
                probes = [dict(test="native_call_execution_test", oracle="callback",
                               executions=6, disabled="requires_pauth_lr" if pc else "requires_pauth",
                               probe=i) for i in range(2 if pc or name.startswith("PAC") else 1)]
                if pc:
                    self.add_dual_models(probes,320 if name.startswith("PAC") else 256)
                else:
                    probes = [dict(p,byte_order=order,word=123)
                              for order in ("le","be") for p in probes]
                    probes += [dict(p,oracle="qemu",disabled=None,scope="return_guest",executions=8,
                                    runtime=self.control_profile(p["byte_order"])) for p in probes]
                rows[name] = dict(features="FEAT_PAuth_LR" if pc else "FEAT_PAuth", probes=probes)
        matrix.check_link_operations(rows)
        for diff in (dict(probe=0), dict(oracle="qemu"), dict(disabled="requires_pauth")):
            with patch.dict(probes[1], diff), self.assertRaises(ValueError):
                matrix.check_link_operations(rows)
        with patch.dict(rows["PACIASP_HI_hints"]["probes"][-1],probe=0), self.assertRaises(ValueError):
            matrix.check_link_operations(rows)
        rows.pop("PACIASP_HI_hints")
        with self.assertRaises(ValueError):
            matrix.check_link_operations(rows)

    @staticmethod
    def pointer_profile(order,fields):
        emulator = "qemu-aarch64_be" if order=="be" else "qemu-aarch64"
        return dict(environment="linux-user",version=emulator+" version 10",
                    cpus=["max"],observed=fields)

    def test_authenticated_load_coverage(self):
        rows = {}
        for word, _, key, update, *_ in authenticated_loads.forms():
            name = "LDR" + key + ("_64W_" if update else "_64_") + "ldst_pac"
            probes = rows.setdefault(name, dict(features="FEAT_PAuth", probes=[]))["probes"]
            for order in ("le", "be"):
                probes.append(dict(test="native_memory_execution_test", oracle="callback",
                                   byte_order=order, word=word, probe=str(word),
                                   disabled="requires_pauth", executions=2))
                probes.append(dict(probes[-1],oracle="qemu",disabled=None,scope="load_guest",
                                   runtime=self.pointer_profile(order,["x0","x1","sp"]),executions=4))
        matrix.check_authenticated_loads(rows)
        for diff in (dict(scope="return_guest"),dict(runtime={}),dict(byte_order="le"),dict(executions=2),dict(word=0)):
            with patch.dict(probes[-1],diff), self.assertRaises(ValueError):
                matrix.check_authenticated_loads(rows)
        for diff in (dict(disabled=None), dict(byte_order="le"), dict(oracle="qemu"), dict(word=0)):
            with patch.dict(probes[-2], diff), self.assertRaises(ValueError):
                matrix.check_authenticated_loads(rows)

    def test_pointer_register_coverage(self):
        rows = {}
        for action in ("PAC", "AUT"):
            for kind in ("I", "D"):
                for key in ("A", "B"):
                    regular = action+kind+key+"_64P_dp_1src"
                    rows[regular] = [(0,1,1),(0,0,1),(0,31,1)]
                    rows[action+kind+"Z"+key+"_64Z_dp_1src"] = [(0,31,1),(31,31,1)]
                    if kind == "I":
                        rows[action+kind+key+"171615_64LR_dp_1src"] = [(30,31,1)]
        for kind in ("I", "D"):
            rows["XPAC"+kind+"_64Z_dp_1src"] = [(0,31,1)]
        rows["PACGA_64P_dp_2src"] = [(0,1,2),(0,31,31)]
        for i, (name, fields) in enumerate(rows.items()):
            link = "171615" in name
            rows[name] = dict(features="FEAT_PAuth_LR" if link else "FEAT_PAuth",
                              probes=[dict(test="native_call_execution_test", oracle="callback",
                                           disabled="requires_pauth_lr" if link else "requires_pauth",
                                           word=(i<<21)|(m<<16)|(n<<5)|d, executions=2)
                                      for d,n,m in fields])
            if link:
                self.add_dual_models(rows[name]["probes"],320)
            else:
                callbacks = rows[name]["probes"]
                probes = rows[name]["probes"] = []
                for order in ("le","be"):
                    for p,(d,n,m) in zip(callbacks,fields):
                        probe = dict(p,byte_order=order,probe=str(p["word"]))
                        probes.append(probe)
                        if d or (name.startswith("AUT") and not n):
                            continue
                        probes.append(dict(probe,oracle="qemu",disabled=None,executions=32,
                                           scope="same_process_registers",
                                           runtime=self.pointer_profile(order,["x0","x1","x2","sp"])))
        matrix.check_pointer_registers(rows)
        probes = rows["PACIA_64P_dp_1src"]["probes"]
        for diff in (dict(disabled=None),dict(oracle="qemu"),dict(word=probes[0]["word"])):
            with patch.dict(probes[2],diff), self.assertRaises(ValueError):
                matrix.check_pointer_registers(rows)
        for diff in (dict(scope="host_callback"),dict(executions=1),dict(byte_order="le"),
                     dict(word=probes[0]["word"]),dict(disabled="requires_pauth"),
                     dict(probe="wrong_site"),dict(runtime={})):
            with patch.dict(probes[-1],diff), self.assertRaises(ValueError):
                matrix.check_pointer_registers(rows)
        probes.pop()
        with self.assertRaises(ValueError):
            matrix.check_pointer_registers(rows)

    def test_checked_atomic_probes(self):
        rows = {i: dict(features="FEAT_THE" if i < 32 else "FEAT_D128 && FEAT_THE",
                        probes=[dict(test="native_memory_execution_test", oracle=oracle,
                                     disabled="requires_the", byte_order=b, word=i, executions=n,
                                     probe=f"checked{i}", native_available=False, nzcv_inputs=16,
                                     scope="descriptor_reference" if oracle=="qemu_sequence" else "descriptor_data_and_flags",
                                     d128_disabled="requires_d128" if i>=32 else None,
                                     consumed_flags=["n","z","c","v"])
                                for oracle,n in (("callback",2), ("qemu_sequence",16), ("integer_model",1040))
                                for b in ("le","be")]) for i in range(64)}
        matrix.check_checked_atomics(rows)
        for diff in (dict(d128_disabled=None),dict(consumed_flags=["n"]),dict(runtime={}),
                     dict(executions=768),dict(scope="host_callback")):
            with patch.dict(rows[63]["probes"][-1],diff), self.assertRaises(ValueError):
                matrix.check_checked_atomics(rows)
        for diff in (dict(byte_order="le"), dict(disabled=None), dict(word=0),
                     dict(oracle="qemu"), dict(executions=1)):
            with patch.dict(rows[63]["probes"][1], diff), self.assertRaises(ValueError):
                matrix.check_checked_atomics(rows)

        # One emulator may enable D128 while the other only supports scalar RCW.
        for i,row in rows.items():
            ref = row["probes"][2 if i<32 else 3]
            ref["native_available"] = True
            row["probes"].append(dict(ref,oracle="qemu",scope="descriptor_guest",
                runtime=dict(environment="linux-user",cpus=["max"],nzcv_inputs=16,
                             version=("qemu-aarch64" if i<32 else "qemu-aarch64_be")+" version 11",
                             observed=["x0","x1","x2","x3","x4","nzcv","memory16"])))
        matrix.check_checked_atomics(rows)
        for diff in (dict(nzcv_inputs=1),dict(observed=["x0","x1","memory16"])):
            with patch.dict(rows[0]["probes"][-1]["runtime"],diff), self.assertRaises(ValueError):
                matrix.check_checked_atomics(rows)
        with patch.dict(rows[0]["probes"][2],nzcv_inputs=0), self.assertRaises(ValueError):
            matrix.check_checked_atomics(rows)
        rows[0]["probes"].pop()
        with self.assertRaises(ValueError):
            matrix.check_checked_atomics(rows)

    def test_bulk_stage_evidence(self):
        from bulk_execution import forms
        rows = {}
        for i,(word,_,kind,step,_) in enumerate(forms()):
            common = dict(test="native_memory_execution_test",word=word,executions=1)
            probes = []
            for order in ("le","be"):
                emulator = "qemu-aarch64_be" if order=="be" else "qemu-aarch64"
                runtime = dict(environment="linux-user",version=emulator+" version 10",
                               cpus=["max"],observed=["x0","x1","x2","nzcv","sequence_memory"])
                probes.append(dict(common,oracle="callback",probe=f"bulk{i}",
                                   byte_order=order,disabled="requires_mops"))
                probes.append(dict(common,oracle="qemu",probe=f"trial{i-step}+{4*step}",
                                   byte_order=order,disabled=None,scope="stage_registers_sequence_memory",
                                   runtime=runtime,mte_disabled="requires_mte" if kind==3 else None))
            rows[i] = dict(features="FEAT_MOPS" if kind < 3 else "FEAT_MOPS && FEAT_MTE",
                           probes=probes)
        matrix.check_bulk_transfers(rows)
        probes = rows[119]["probes"]
        for change in (dict(byte_order="le"),dict(mte_disabled=None),dict(runtime={})):
            with patch.dict(probes[3], change), self.assertRaises(ValueError):
                matrix.check_bulk_transfers(rows)
        with patch.dict(rows[119], probes=probes[:1]), self.assertRaises(ValueError):
            matrix.check_bulk_transfers(rows)
        for change in (dict(disabled=None), dict(word=0), dict(oracle="qemu")):
            with patch.dict(probes[0], change), self.assertRaises(ValueError):
                matrix.check_bulk_transfers(rows)
        for change in (dict(probe="trial117+4"),dict(scope="host_callback"),
                       dict(executions=0),dict(word=0),dict(oracle="callback")):
            with patch.dict(probes[1], change), self.assertRaises(ValueError):
                matrix.check_bulk_transfers(rows)

    def test_ordered_pairs_require_both_orders_and_discard_forms(self):
        rows = {}
        for op in ("LDAP", "LDAPP", "STLP"):
            cases = [dict(word=a | b << 16 | base << 5, byte_order=order, oracle=kind, probe=f"{base}_{a}_{b}",
                          test="native_memory_execution_test", disabled="requires_lscp", executions=count,
                          scope="ordered_reference" if kind=="qemu_sequence" else None,native_available=False)
                     for kind,count in (("callback",2), ("integer_model",16), ("qemu_sequence",16))
                     for order in ("le","be") for base in (3,31) for a in (0,31) for b in (1,31)
                     if op == "STLP" or a != b]
            rows[op+"_64_ldiappstilp"] = dict(features="FEAT_LSCP", mnemonic=op,
                                              probes=cases)
        matrix.check_ordered_pairs(rows)
        for row in rows.values():
            cases = row["probes"]
            with patch.dict(row, probes=[p for p in cases if (p["word"] >> 5) & 31 == 3]), self.assertRaises(ValueError):
                matrix.check_ordered_pairs(rows)
            with patch.dict(row, probes=cases[:-1]), self.assertRaises(ValueError):
                matrix.check_ordered_pairs(rows)
            for change in (dict(disabled=None), dict(oracle="qemu"), dict(executions=1)):
                with patch.dict(cases[0], change), self.assertRaises(ValueError):
                    matrix.check_ordered_pairs(rows)

    def test_ordered_variants_require_matching_words_and_complete_pairs(self):
        for op, words in (("LDAPUR", [16<<12, 496<<12]), ("STL1", [0,1<<30]),
                          ("LDAPR", [0,31]), ("LDIAPP", [1<<16, (1<<16)|31, 31<<16])):
            stack = {"LDAPUR": words[:1], "STL1": words}.get(op, [])
            words = [w | (3 << 5) for w in words] + [w | (31 << 5) for w in stack]
            probes = [dict(word=w, byte_order=order, oracle=kind, probe=str(w),
                           test="native_memory_execution_test", disabled="requires_rcpc3", executions=n,
                           scope="ordered_reference" if kind=="qemu_sequence" else None,native_available=False)
                      for kind,n in (("callback",2), ("integer_model",16), ("qemu_sequence",16))
                      for order in ("le","be") for w in words]
            row = dict(mnemonic=op, probes=probes)
            matrix.check_ordered_forms(row, op, "requires_rcpc3")
            with patch.dict(row, probes=[p for p in probes if p["word"] != words[0]]), self.assertRaises(ValueError):
                matrix.check_ordered_forms(row, op, "requires_rcpc3")
            with patch.dict(probes[-1], word=words[0]), self.assertRaises(ValueError):
                matrix.check_ordered_forms(row, op, "requires_rcpc3")

            for p in probes:
                if p["oracle"]=="qemu_sequence" and p["byte_order"]=="le":
                    p["native_available"] = True
            with self.assertRaises(ValueError):
                matrix.check_ordered_forms(row, op, "requires_rcpc3")
            probes.extend(dict(p,oracle="qemu",scope="ordered_guest",
                               runtime=dict(environment="linux-user",cpus=["max"],
                                            version="qemu-aarch64 version 11",
                                            observed=["x0","x1","v0","base","memory128"]))
                          for p in probes[:] if p["native_available"])
            matrix.check_ordered_forms(row, op, "requires_rcpc3")
            # Support may differ even between two variants of one mnemonic.
            one = probes[-1]
            ref = next(p for p in probes if p["oracle"]=="qemu_sequence" and
                       p["word"]==one["word"] and p["byte_order"]=="le")
            with patch.dict(ref,native_available=False):
                with self.assertRaises(ValueError):
                    matrix.check_ordered_forms(row, op, "requires_rcpc3")
                with patch.dict(row,probes=probes[:-1]):
                    matrix.check_ordered_forms(row, op, "requires_rcpc3")
            for change in (dict(probe="wrong"),dict(executions=1),dict(byte_order="be"),
                           dict(runtime={}),dict(scope="ordered_reference")):
                with patch.dict(probes[-1],change), self.assertRaises(ValueError):
                    matrix.check_ordered_forms(row, op, "requires_rcpc3")

    def test_callback_evidence_is_not_guest_execution(self):
        probes = [dict(word=1, probe="access", disabled="requires_lsui",
                       executions=2, byte_order="le", oracle="callback")]
        patterns = {"access": (3, 1, ())}
        rows = {"access": dict(features="FEAT_LSUI")}
        with patch.object(matrix, "PROBES", {"lsui.o.le": "test"}):
            def link():
                with patch.object(Path, "read_text", return_value=matrix.json.dumps(probes)):
                    return matrix.link_probes(rows, patterns, Path("."))
            evidence, gaps = link()
            self.assertFalse(gaps)
            self.assertNotIn("execution", evidence["access"])
            self.assertEqual(rows["access"]["probes"][0]["scope"], "host_callback")
            with patch.dict(probes[0], oracle="qemu"), self.assertRaises(ValueError):
                link()
            with patch.dict(rows["access"], features="FEAT_LSE"), self.assertRaises(ValueError):
                link()

        with patch.object(matrix, "PROBES", {"lsfe.o.le": "test"}), \
                patch.dict(rows["access"], features="FEAT_LSFE", probes=[]), \
                patch.dict(probes[0], disabled="requires_lsfe"):
            evidence, gaps = link()
            self.assertFalse(gaps)
            self.assertNotIn("execution", evidence["access"])
            self.assertEqual(rows["access"]["probes"][0]["scope"], "host_callback")
            with patch.dict(rows["access"], features="FEAT_LSUI"), self.assertRaises(ValueError):
                link()

    def test_lsfe_requires_both_register_cases_and_byte_orders(self):
        modes = [dict(oracle="callback", byte_order=order, word=word,
                      executions=4625, disabled="requires_lsfe")
                 for order in ("le", "be") for word in (1 << 16, (31 << 16) | 31)]
        rows = {i: dict(features="FEAT_LSFE", probes=modes, mnemonic="LDFADD")
                for i in range(120)}
        matrix.check_floating_atomics(rows)
        for change in (dict(oracle="qemu"), dict(byte_order="be"), dict(word=1 << 16),
                       dict(disabled="requires_lsui"), dict(executions=4624)):
            with patch.dict(modes[1], change), self.assertRaises(ValueError):
                matrix.check_floating_atomics(rows)
        with patch.dict(rows[0], mnemonic="STFADD"), self.assertRaises(ValueError):
            matrix.check_floating_atomics(rows)

    def test_accessible_memory_does_not_prove_lsui_execution(self):
        probe = dict(word=1, probe="transfer0", disabled="requires_lsui", executions=4,
                     byte_order="le", oracle="qemu_sequence")
        rows = {"access": dict(features="FEAT_FP && FEAT_LSUI")}
        with patch.object(matrix, "PROBES", {"accessible.le": "test"}), patch.object(
                Path, "read_text", return_value=matrix.json.dumps([probe])):
            evidence, gaps = matrix.link_probes(rows, {"access": (3, 1, ())}, Path("."))
            self.assertFalse(gaps)
            self.assertNotIn("execution", evidence["access"])
            self.assertEqual(rows["access"]["probes"][0]["scope"], "accessible_memory_sequence")

    def test_lsui_model_rejects_mislabeled_guest_and_other_features(self):
        probe = dict(word=1, probe="transfer0", disabled="requires_lsui", executions=1024,
                     byte_order="le", oracle="integer_model")
        rows = {"access": dict(features="FEAT_LSUI")}
        with patch.object(matrix, "PROBES", {"privilege.le": "test"}):
            def link():
                with patch.object(Path, "read_text", return_value=matrix.json.dumps([probe])):
                    return matrix.link_probes(rows, {"access": (3, 1, ())}, Path("."))
            evidence, gaps = link()
            self.assertFalse(gaps)
            self.assertIn("execution", evidence["access"])
            self.assertEqual(rows["access"]["probes"][0]["scope"], "modeled_privilege_and_data")
            with patch.dict(probe, oracle="qemu"), self.assertRaises(ValueError):
                link()
            with patch.dict(rows["access"], features="FEAT_LSE"), self.assertRaises(ValueError):
                link()

    def test_lsui_requires_matching_forms_and_faults(self):
        modes = [dict(oracle=oracle, byte_order=order, word=1, probe="transfer0",
                      test="native_memory_execution_test",
                      executions=count, disabled="requires_lsui", native_available=False,
                      scope="accessible_memory_sequence" if oracle=="qemu_sequence" else None)
                 for oracle, count in (("callback", 2), ("qemu_sequence", 4), ("integer_model", 1024))
                 for order in ("le", "be")]
        rows = {str(i): dict(features="FEAT_LSUI", probes=[dict(p, word=i+1) for p in modes])
                for i in range(64)}
        modes = rows["0"]["probes"]
        matrix.check_unprivileged_transfers(rows)
        for i in range(len(modes)):
            with patch.dict(rows["0"], probes=modes[:i]+modes[i+1:]), self.assertRaises(ValueError):
                matrix.check_unprivileged_transfers(rows)
        for change in (dict(word=2), dict(byte_order="le"), dict(executions=1),
                       dict(disabled="requires_lse"), dict(probe="other"), dict(oracle="qemu")):
            with patch.dict(modes[-1], change), self.assertRaises(ValueError):
                matrix.check_unprivileged_transfers(rows)

        for row in rows.values():
            [ref] = [p for p in row["probes"] if p["oracle"]=="qemu_sequence" and p["byte_order"]=="be"]
            ref["native_available"] = True
            row["probes"].append(dict(ref,oracle="qemu",scope="accessible_guest",
                runtime=dict(environment="linux-user",version="qemu-aarch64_be version 11",cpus=["max"],
                             observed=["x0","x1","x2","x3","x4","v0","v1","memory64"])))
        matrix.check_unprivileged_transfers(rows)
        with patch.dict(modes[3],native_available=False), patch.dict(rows["0"],probes=modes[:-1]):
            matrix.check_unprivileged_transfers(rows)
        for change in (dict(word=2),dict(executions=1),dict(probe="wrong"),dict(runtime={}),
                       dict(scope="ordered_guest"),dict(byte_order="le")):
            with patch.dict(modes[-1],change), self.assertRaises(ValueError):
                matrix.check_unprivileged_transfers(rows)
        modes.pop()
        with self.assertRaises(ValueError):
            matrix.check_unprivileged_transfers(rows)

    def test_half_matrix_modes(self):
        rows = {}
        for output, feature, base in (("FP16", "f16mm", 0x4ec2ec20),
                                      ("FP32", "f16f32mm", 0x4e42ec20)):
            probes = [dict(word=base | dst, disabled="requires_"+feature,
                           oracle="qemu_sequence", executions=256) for dst in range(3)]
            rows["FMMLA_asimd_FP16"+output] = dict(features="FEAT_"+feature.upper(),
                                                   probes=probes)
        matrix.check_half_matrix(rows)
        for row in rows.values():
            probes = row["probes"]
            for change in (dict(word=probes[0]["word"]), dict(oracle="qemu"),
                           dict(disabled="requires_f16f32dot"), dict(executions=255)):
                with patch.dict(probes[-1], change), self.assertRaises(ValueError):
                    matrix.check_half_matrix(rows)

    def test_half_dot_modes(self):
        rows = {}
        for name, words in (("FDOT_asimdsame2_FP16FP32", [0x0e82fc20]),
                            ("FDOT_asimdelem_FP16FP32",
                             [0x0f429020, 0x0f629020, 0x0f429820, 0x0f629820])):
            probes = [dict(word=word | q << 30 | dst, disabled="requires_f16f32dot",
                           oracle="qemu_sequence", executions=256)
                      for word in words for q in range(2) for dst in range(3)]
            rows[name] = dict(features="FEAT_F16F32DOT", probes=probes)
        matrix.check_half_dot(rows)
        for row in rows.values():
            probes = row["probes"]
            for change in (dict(word=probes[0]["word"]), dict(oracle="qemu"),
                           dict(disabled="requires_bf16"), dict(executions=255)):
                with patch.dict(probes[-1], change), self.assertRaises(ValueError):
                    matrix.check_half_dot(rows)

    def test_tagged_offset_evidence(self):
        rows = {}
        for op, base in (("ADDG", 0x91800000), ("SUBG", 0xd1800000)):
            probes = [dict(test="native_elf_cli_test", oracle="qemu", executions=1280,
                           word=base | units << 16 | step << 10 | src << 5, disabled="requires_mte",
                           byte_order=order, runtime=dict(
                               environment="linux-user", cpus=["max"], observed=["x0","x1","nzcv","sp"],
                               version=("qemu-aarch64_be" if order=="be" else "qemu-aarch64")+" version 10",
                               tag_masks=[0,0xffff,0x8421,8,0xaaaa], nzcv_inputs=16))
                      for order in ("le","be")
                      for src in (0,1,31) for units in (0,1,63) for step in (0,1,7,15)]
            rows[op + "_64_addsub_immtags"] = dict(features="FEAT_MTE", probes=probes)
        matrix.check_tagged_offsets(rows)
        with patch.dict(rows["SUBG_64_addsub_immtags"], probes=probes[:36]), self.assertRaises(ValueError):
            matrix.check_tagged_offsets(rows)
        for change in (dict(tag_masks=[0]), dict(nzcv_inputs=1), dict(cpus=["cortex-a53"])):
            with patch.dict(probes[-1]["runtime"], change), self.assertRaises(ValueError):
                matrix.check_tagged_offsets(rows)
        for change in (dict(word=probes[0]["word"]), dict(oracle="integer_model"),
                       dict(disabled=None), dict(executions=1279), dict(word=probes[-1]["word"] | 31)):
            with patch.dict(probes[-1], change), self.assertRaises(ValueError):
                matrix.check_tagged_offsets(rows)

    def test_pointer_difference_roles(self):
        rows = {}
        for name, base in (("SUBP", 0x9ac00000), ("SUBPS", 0xbac00000)):
            probes = [dict(test="native_elf_cli_test", oracle="qemu", executions=256,
                           word=base | m << 16 | n << 5 | d, disabled="requires_mte")
                      for n, m in ((0,1), (1,0), (31,1), (0,31), (31,31)) for d in (0,31)]
            rows[name + "_64S_dp_2src"] = dict(features="FEAT_MTE", probes=probes)
        tags = [dict(test="native_elf_cli_test", oracle="qemu", executions=256,
                     word=0x9ac01400 | m << 16 | n << 5 | d, disabled="requires_mte")
                for n in (0,1,31) for m in (0,1,31) for d in (0,1,31)]
        rows["GMI_64G_dp_2src"] = dict(features="FEAT_MTE", probes=tags)
        matrix.check_tag_arithmetic(rows)
        for cases in (probes, tags):
            for change in (dict(word=cases[0]["word"]), dict(oracle="integer_model"),
                           dict(disabled=None), dict(executions=255)):
                with patch.dict(cases[-1], change), self.assertRaises(ValueError):
                    matrix.check_tag_arithmetic(rows)

    def test_consistent_branch_conditions(self):
        probes = [dict(test="native_elf_cli_test", oracle="qemu", executions=256,
                       word=0x54000070 | cc, disabled="requires_hbc") for cc in range(16)]
        rows = {"BC_only_condbranch": dict(features="FEAT_HBC", probes=probes)}
        matrix.check_consistent_branches(rows)
        for change in (dict(word=probes[0]["word"]), dict(oracle="integer_model"),
                       dict(disabled=None), dict(executions=255)):
            with patch.dict(probes[-1], change), self.assertRaises(ValueError):
                matrix.check_consistent_branches(rows)

    def test_atomic_pair_mode_and_gate(self):
        probes = [dict(test="native_atomic_pair_execution_test", oracle="qemu",
                       byte_order=order, word=word, disabled="requires_lse128", executions=1,
                       runtime=dict(environment="linux-user", cpus=["max"],
                                    version=("qemu-aarch64_be" if order=="be" else "qemu-aarch64")+" version 10",
                                    observed=["x0","x1","x3","x4","memory16"]))
                  for order in ("le", "be") for word in range(4)]
        rows = {name: dict(features="FEAT_LSE128", probes=probes)
                for name in matrix.ATOMIC_PAIRS}
        matrix.check_atomic_pairs(rows)
        for change in (dict(word=2), dict(word=4), dict(byte_order="le"),
                       dict(disabled="requires_lse"), dict(runtime={}), dict(executions=0)):
            with patch.dict(probes[-1], change), self.assertRaises(ValueError):
                matrix.check_atomic_pairs(rows)

    def test_general_pair_requires_same_body_and_runtime_contract(self):
        def probe(order, site, version="11", **fields):
            emulator = "qemu-aarch64_be" if order == "be" else "qemu-aarch64"
            return dict(test="run", byte_order=order, word=42, probe=site, oracle="qemu",
                        case_id="a"*64, executions=16, runtime=dict(
                            environment="linux-user", cpus=["max"], observed=["nzcv"],
                            version=emulator+" version "+version, **fields))

        def snapshot(pair):
            return dict(sha256="same", forms={"A":dict(group="general", evidence={}, probes=pair)})

        left, right = probe("le", "probe1"), probe("be", "probe2")
        self.assertEqual(matrix.general_runtime_class([left, right]), "observed")
        legacy = dict(right)
        del legacy["case_id"]
        for other in (dict(right, case_id="b"*64), legacy, probe("be", "probe2", "10"),
                      probe("be", "probe2", tag_masks=[1, 2])):
            other["probe"] = left["probe"]
            self.assertEqual(matrix.general_runtime_class([left, other]), "unpaired")
            with self.assertRaises(ValueError):
                matrix.check_regression(snapshot([left, right]), snapshot([left, other]))
        matrix.check_regression(snapshot([left, right]),
                                snapshot([probe("le", "p", "12"), probe("be", "q", "12")]))

    def test_require_general_execution(self):
        probes = [dict(test="run",byte_order=order,word=1,probe="site",oracle="qemu",
                       scope="compare_branch_guest",executions=1,
                       runtime=dict(environment="linux-user",cpus=["max"],observed=["x0"]))
                  for order in ("le","be")]
        def inventory(extra,passed=True):
            rows = {name:dict(group="general",revision="test",features="FEAT_test",probes=items)
                    for name,items in (("first",probes),("second",extra))}
            return matrix.report(rows,[],{},{"run"} if passed else set())
        matrix.require_general_execution(inventory(probes),["FEAT_test"])
        for change in (dict(executions=2), dict(disabled="requires_cmpbr"),
                       dict(scope="ordered_guest"), dict(oracle="callback"),
                       dict(runtime=dict(probes[1]["runtime"],observed=["x1"])),
                       dict(runtime=dict(probes[1]["runtime"],nzcv_inputs=16))):
            mismatched = [probes[0], dict(probes[1], **change)]
            self.assertEqual(matrix.general_runtime_class(mismatched), "unpaired")
            with self.assertRaises(ValueError):
                matrix.require_general_execution(inventory(mismatched), ["FEAT_test"])
        for data in (inventory(probes[:1]), inventory([]), inventory(probes,False),
                     inventory([dict(p,scope="guarded_store_fault") for p in probes])):
            with self.assertRaises(ValueError):
                matrix.require_general_execution(data,["FEAT_test"])
        with self.assertRaises(ValueError):
            matrix.require_general_execution(inventory(probes),["FEAT_test","FEAT_typo"])

    def test_general_runtime_inventory_separates_non_data_observations(self):
        def row(scope):
            return dict(group="general",revision="unspecified",features="FEAT_test",
                        probes=[dict(test="run",byte_order=order,word=1,probe="site",oracle="qemu",
                                     scope=scope,executions=1,
                                     runtime=dict(environment="linux-user",cpus=["max"],observed=["x0"]))
                                for order in ("le","be")])

        rows = {scope:row(scope) for scope in ("ordered_guest","preserved_hint_state",
                                                "synchronous_trap","guarded_store_fault","tag_block_fault")}
        rows["different_sites"] = row("ordered_guest")
        rows["different_sites"]["probes"][1]["probe"] = "other"
        rows["different_words"] = row("ordered_guest")
        rows["different_words"]["probes"][1]["word"] = 2
        rows["unsupported"] = dict(row("ordered_guest"),probes=[
            dict(test="run",oracle="qemu_sequence",native_available=False)])
        data = matrix.report(rows,[],{},{"run"})
        inventory = data["general_linux_user_max"]
        self.assertEqual(inventory["counts"],dict(observed=1,hint_state=1,expected_trap=1,
                                                  fault_only=2,unpaired=2,extension_unavailable=1))
        self.assertEqual(inventory["by_feature"]["observed"]["FEAT_test"],["ordered_guest"])
        for order in ("le","be"):
            bucket = data["groups"]["group=general"]
            self.assertEqual(bucket["observed/linux-user/max/"+order],3)
            self.assertEqual(bucket["hint_state/linux-user/max/"+order],1)
            self.assertEqual(bucket["expected_trap/linux-user/max/"+order],1)
            self.assertEqual(bucket["fault_only/linux-user/max/"+order],2)
        skipped = matrix.report(rows,[],{},set())
        self.assertEqual(skipped["general_linux_user_max"]["counts"],{"unmeasured":len(rows)})

    def test_runtime_category_and_site_cannot_silently_regress(self):
        def snapshot(**changes):
            p = dict(test="run",word=42,probe="leaf",byte_order="le",oracle="qemu",
                     scope="ordered_guest",runtime=dict(environment="linux-user",cpus=["max"]))
            p.update(changes)
            return dict(sha256="same",forms={"A":dict(evidence={},probes=[p])})
        for change in (dict(word=43),dict(probe="other"),dict(scope="guarded_store_fault"),
                       dict(scope="preserved_hint_state"),dict(scope="synchronous_trap")):
            with self.assertRaises(ValueError):
                matrix.check_regression(snapshot(),snapshot(**change))

    def test_stable_runtime_site_survives_ordinal_insertion(self):
        def snapshot(probe, case=None, **changes):
            p = dict(test="run", word=42, probe=probe, byte_order="le", oracle="qemu",
                     runtime=dict(environment="linux-user", cpus=["max"]))
            p.update(changes)
            if case is not None:
                p["case_id"] = case
            return dict(sha256="same", forms={"A":dict(evidence={}, probes=[p])})
        first, second = "1" * 64, "2" * 64
        old = snapshot("probe7", first)
        matrix.check_regression(old, snapshot("probe8", first))
        matrix.check_regression(snapshot("probe7"), old)  # Legacy baseline, unchanged ordinal.
        for removed in (snapshot("probe7", second), snapshot("probe7"),
                        snapshot("probe8", first, word=43), snapshot("probe8", first, byte_order="be")):
            with self.assertRaises(ValueError):
                matrix.check_regression(old, removed)
        duplicated = snapshot("probe7", first)
        duplicated["forms"]["A"]["probes"].append(snapshot("probe8", first)["forms"]["A"]["probes"][0])
        with self.assertRaises(ValueError):
            matrix.check_regression(duplicated, old)

    def test_system_profile_dependencies(self):
        self.assertEqual(dict(matrix.system_profile_cases("CHKFEAT_HF_hints", "FEAT_CHK", 0xd503251f))[
            "arm64+chk"], "nop")
        for name, feature, word, gate in (
                ("MSR_SI_pstate", "unspecified", 0xd503403f, "ssbs"),
                ("CFINV_M_pstate", "FEAT_FlagM", 0xd500401f, "flagm"),
                ("PACM_HI_hints", "FEAT_PAuth_LR", 0xd50324ff, "pauth-lr")):
            cases = dict(matrix.system_profile_cases(name, feature, word))
            self.assertEqual(cases["arm64+"+gate], "accepted")
            self.assertEqual(cases["arm64+"+matrix.PRIOR_LEVEL[gate] if gate in matrix.PRIOR_LEVEL else "arm64"],
                             "requires_"+gate.replace("-", "_"))
        self.assertEqual(dict(matrix.system_profile_cases("HINT_HM_hints", "unspecified", 0xd503213f))["arm64"], "nop")
        with self.assertRaises(ValueError):
            list(matrix.system_profile_cases("NEW", "FEAT_unknown", 0))

    def test_scalable_predicate_requires_all_destination_encodings_and_lengths(self):
        name, base = "pfalse_p_", 0x2518e400
        sizes = {"max": list(range(128, 2049, 128)), "a64fx": [512],
                 "neoverse-v1": [256], "neoverse-n2": [128]}
        sites = [dict(byte_order=order, word=base | pd, test="native_sve_predicate_test",
                      scope="scalable_predicate_init", oracle="qemu", disabled="requires_sve",
                      executions=len(lengths), runtime=dict(environment="linux-user", vector_bits=lengths, cpus=[cpu]))
                 for order in ("le", "be") for pd in range(16) for cpu, lengths in sizes.items()]
        with patch.object(matrix, "SVE_PREDICATE_FORMS", {name: base}):
            matrix.check_scalable_predicates({name: {"probes": sites}})
            wrong_length = dict(sites[-1]["runtime"], vector_bits=[256])
            for changed in (sites[:-1], sites[:-1] + sites[:1],
                            sites[:-1] + [dict(sites[-1], executions=15)],
                            sites[:-1] + [dict(sites[-1], runtime=wrong_length)],
                            sites[:-1] + [dict(sites[-1], scope="scalable_length_query")]):
                with self.assertRaises(ValueError):
                    matrix.check_scalable_predicates({name: {"probes": changed}})

    def test_predicate_reads_distinguish_decoded_destinations_from_runtime_sites(self):
        name = "cntp_r_p_p_"
        all_words = matrix.scalable_predicate_read_words(name, range(32))
        runtime = matrix.scalable_predicate_read_words(name, (0, 17, 31))
        self.assertEqual(len(all_words), 4 * 16 * 16 * 32)
        self.assertEqual({w & 31 for w in runtime}, {0, 17, 31})
        self.assertLess(runtime, all_words)
        lengths = list(range(128, 2049, 128))
        word = min(runtime)
        sites = [dict(byte_order=order, word=word, test="native_sve_predicate_reads_test",
                      scope="scalable_predicate_count", oracle="qemu", disabled="requires_sve",
                      executions=len(lengths)*7, runtime=dict(environment="linux-user", vector_bits=lengths,
                                                             cpus=["max"], predicate_pairs=7))
                 for order in ("le", "be")]
        def check(records):
            matrix.check_scalable_probes(name, records, {word}, "native_sve_predicate_reads_test",
                                         "scalable_predicate_count", samples=("predicate_pairs", 7))
        check(sites)
        with self.assertRaises(ValueError):
            check(sites[:-1] + [dict(sites[-1], runtime=dict(sites[-1]["runtime"], predicate_pairs=6))])

    def test_predicate_logic_rejects_alias_coverage_replaced_at_equal_count(self):
        from sve_predicate_logic import fixtures
        name = "and_p_p_pp_z"
        base, _ = matrix.SVE_PREDICATE_LOGIC_FORMS[name]
        words = {case.word for case in fixtures() if case.kind=="and" and not case.flags}
        matrix.check_predicate_logic_shapes(name, base, words)
        missing_all_equal = words - {base}
        extra_distinct = base | (3 << 16) | (1 << 5) | 2
        self.assertNotIn(extra_distinct, words)
        self.assertEqual(len(missing_all_equal | {extra_distinct}), len(words))
        with self.assertRaises(ValueError):
            matrix.check_predicate_logic_shapes(name, base, missing_all_equal | {extra_distinct})

    def test_predicate_permutation_keeps_decode_and_oracle_limits_separate(self):
        from sve_predicate_permute import fixtures
        name = "uzp1_p_pp_"
        base = matrix.SVE_PREDICATE_PERMUTE_FORMS[name]
        words = {c.word for c in fixtures() if c.kind=="uzp" and c.part==0}
        matrix.check_predicate_permute_shapes(name, base, words)
        self.assertEqual(len(matrix.scalable_predicate_permute_words(base)), 4*16**3)
        with self.assertRaises(ValueError):
            matrix.check_predicate_permute_shapes(name, base, {w for w in words if (w >> 22) & 3 != 3})
        lengths = [bits for bits in range(128,2049,128) if bits != 640]
        sites = [dict(byte_order=order, word=base, test="native_sve_predicate_permute_test",
                      scope="scalable_predicate_permute", oracle="qemu", disabled="requires_sve",
                      executions=len(lengths)*5, runtime=dict(environment="linux-user", cpus=["max"],
                          vector_bits=lengths, predicate_inputs=5, oracle_limited_vector_bits=[640]))
                 for order in ("le", "be")]
        def check(records, limits):
            matrix.check_scalable_probes(name, records, {base}, "native_sve_predicate_permute_test",
                                         "scalable_predicate_permute", samples=("predicate_inputs", 5),
                                         oracle_limits=limits)
        check(sites, matrix.SVE_UZP_ORACLE_LIMITS)
        with self.assertRaises(ValueError):
            check(sites, None)
        with self.assertRaises(ValueError):
            check(sites[:-1] + [dict(sites[-1], executions=len(lengths)*5 + 5)], matrix.SVE_UZP_ORACLE_LIMITS)

    def test_regression_keeps_each_scalable_state(self):
        def snapshot(lengths=None, scope="scalable_predicate_init"):
            runtime = dict(environment="linux-user", cpus=["max"])
            if lengths is not None:
                runtime["vector_bits"] = lengths
            probe = dict(test="run", byte_order="le", word=0x2518e000, probe="predicate", oracle="qemu",
                         scope=scope, runtime=runtime)
            return dict(sha256="same", forms={"A": dict(evidence={}, probes=[probe])})

        old = snapshot([128, 256])
        matrix.check_regression(old, snapshot([128, 256, 512]))
        matrix.check_regression(snapshot(), old)
        for changed in (snapshot([128]), snapshot(), snapshot([128, 256], "scalable_predicate_flags")):
            with self.assertRaises(ValueError):
                matrix.check_regression(old, changed)

    def test_stage_loss_despite_equal_totals(self):
        def snapshot(first, second):
            return {"sha256": "same", "forms": {
                "A": {"evidence": {first: "test"}}, "B": {"evidence": {second: "test"}}}}
        old = snapshot("decode", "output")
        matrix.check_regression(old, old)
        with self.assertRaises(ValueError):
            matrix.check_regression(old, snapshot("output", "decode"))

    def test_order_and_oracle_loss(self):
        def snapshot(*probes):
            row = {"evidence": {"execution": "run"}, "probes": [
                dict(test="run", byte_order=order, oracle=oracle) for order, oracle in probes]}
            return {"sha256": "same", "forms": {"A": row}}

        old = snapshot(("le", "qemu"), ("be", "qemu"))
        matrix.check_regression(old, old)
        for changed in (snapshot(("le", "qemu")),
                        snapshot(("le", "qemu"), ("be", "integer_model"))):
            with self.assertRaises(ValueError):
                matrix.check_regression(old, changed)

    @patch.object(matrix.subprocess, "run")
    def test_skipped_is_not_evidence(self, run):
        for failure in ("skipped", "failure", "error"):
            result = ET.Element("testsuite")
            for name in set(matrix.HINT.values()) | set(matrix.PROBES.values()):
                case = ET.SubElement(result, "testcase", name=name, status="run")
            ET.SubElement(case, failure)
            with patch.object(matrix.ET, "parse", return_value=result), self.assertRaises(ValueError):
                matrix.measure(Path("."), Path("unused.xml"))


if __name__ == "__main__":
    unittest.main()
