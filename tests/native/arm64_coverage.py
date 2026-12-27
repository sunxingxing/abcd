# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Audit a pinned Arm specification offline, independently of the decoder."""

import argparse
from collections import Counter, defaultdict
from functools import lru_cache
import hashlib
import json
import os
import re
from pathlib import Path
import subprocess
import tarfile
import tempfile
import xml.etree.ElementTree as ET

RELEASE = "2026-03"
DIGEST = "40954b8af39dbd35863c13fee1ee3e1b95bf9d77c7d460f7cbcbff1169abc8e8"
PREFIX = f"ISA_A64_xml_A_profile-{RELEASE}/"
STAGES = ("decode", "lift", "effects", "output", "negative", "execution",
          "feature_gate", "runtime_state")
# A passing test supplies evidence only for the specific property it checks.
# QEMU memory equality cannot establish microarchitectural ordering.
HINT = dict(decode="native_arm64_test", lift="native_memory_execution_test",
            effects="common_effects_test", output="native_memory_execution_test",
            negative="native_arm64_test")
EVIDENCE = {name + "_HI_hints": HINT for name in
            ("DGH", "CSDB", "YIELD", "SEV", "SEVL", "NOP")}
# Signed displacement limits, both decode profiles and AL/NV control edges.
EVIDENCE["BC_only_condbranch"] = dict(decode="native_branch_offsets_test",
                                       negative="native_branch_offsets_test")
for form in ("CLREX_BN", "DMB_BO", "DSB_BO", "ISB_BI", "SB_only"):
    EVIDENCE[form + "_barriers"] = dict(
        decode="native_arm64_test", effects="common_effects_test",
        lift="native_memory_execution_test", output="native_memory_execution_test",
        negative="native_arm64_test")
# Host callbacks check addresses and ordering. They provide no independent
# evidence about a processor's implementation-defined cache behavior.
for form in ("PRFM_P_ldst_pos", "PRFM_P_ldst_regoff", "PRFM_P_loadlit",
             "PRFUM_P_ldst_unscaled", "RPRFM_R_ldst_regoff"):
    EVIDENCE[form] = dict(HINT)
for form in ("PRFM_P_ldst_pos", "RPRFM_R_ldst_regoff"):
    EVIDENCE[form]["feature_gate"] = "native_memory_execution_test"
# The decoder test exercises all imm9 values, both base roles, the
# neighboring reserved slots and the normal/fault access request. User-mode
# execution alone cannot prove the effective privilege of a system access.
for form in ("LDTRB_32", "LDTRH_32", "LDTRSB_32", "LDTRSB_64",
             "LDTRSH_32", "LDTRSH_64", "LDTRSW_64", "LDTR_32", "LDTR_64",
             "STTRB_32", "STTRH_32", "STTR_32", "STTR_64"):
    EVIDENCE[form + "_ldst_unpriv"] = dict(
        decode="native_arm64_test", negative="native_arm64_test",
        effects="native_arm64_test")


# The RCpc3 host tests check emitted callback contracts. They do not
# demonstrate guest execution or interprocessor memory ordering.
def rcpc3_transfers():
    for lane, vector, scalar, pair, direction in (
            ("LDAP1", "LDAPUR", "LDAPR", "LDIAPP", "L"),
            ("STL1", "STLUR", "STLR", "STILP", "S")):
        yield f"{lane}_asisdlso_D1"
        for width in "BHSDQ":
            yield f"{vector}_{width}_ldapstl_simd"
        for width, suffix in ((32,"E"), (64,"S")):
            yield f"{scalar}_{width}{direction}_ldapstl_writeback"
            yield f"{pair}_{width}{direction}_ldiappstilp"
            yield f"{pair}_{width}{direction}{suffix}_ldiappstilp"


for form in rcpc3_transfers():
    EVIDENCE[form] = dict(decode="native_arm64_test", effects="native_arm64_test",
                          negative="native_arm64_test")


def vector_transfers():
    # The byte register-offset form has distinct LSL and extension encodings.
    for op in ("LD", "ST"):
        for width in "BHSDQ":
            yield f"{op}UR_{width}_ldst_unscaled"
            for mode in ("pos", "immpre", "immpost", "regoff"):
                yield f"{op}R_{width}_ldst_{mode}"
        yield f"{op}R_BL_ldst_regoff"
        for width in "SDQ":
            yield f"{op}NP_{width}_ldstnapair_offs"
            for mode in ("off", "pre", "post"):
                yield f"{op}P_{width}_ldstpair_{mode}"
    for width in "SDQ":
        yield f"LDR_{width}_loadlit"


for form in vector_transfers():
    EVIDENCE[form] = dict(decode="native_arm64_test", effects="native_arm64_test",
                          negative="native_arm64_test")


def require(condition, detail):
    if not condition:
        raise ValueError(detail)


for form in ("UDF_only_perm_undef", "BRK_EX_exception"):
    EVIDENCE[form] = dict(
        decode="native_arm64_test", effects="native_arm64_test",
        negative="native_arm64_test", lift="native_call_execution_test",
        output="native_call_execution_test", execution="native_call_execution_test")

ATOMIC_PAIRS = {op+suffix+"_128_memop_128"
                for op in ("LDCLRP", "LDSETP", "SWPP")
                for suffix in ("", "A", "L", "AL")}
for form in ATOMIC_PAIRS:
    EVIDENCE[form] = dict(decode="native_arm64_test", negative="native_arm64_test",
                          effects="native_arm64_test")


FAULT_SCOPES = {"guarded_store_fault": ("SIGSEGV",10), "tag_block_fault": ("SIGILL",1),
                "exception_return_fault": ("SIGILL",1)}

SVE_LENGTH_FORMS = {f"cnt{width}_r_s_": 0x0420e000 | (size << 22)
                    for size, width in enumerate("bhwd")}
SVE_LENGTH_FORMS["rdvl_r_i_"] = 0x04bf5000
SVE_ADDRESS_FORMS = {"addvl_r_ri_": 0x04205000, "addpl_r_ri_": 0x04605000}
SVE_LENGTH_FORMS.update(SVE_ADDRESS_FORMS)
SVE_LANE_UPDATES = {f"{form}{width}_r_rs_": base | (size << 22)
                    for size, width in enumerate("bhwd")
                    for form, base in (("inc", 0x0430e000), ("dec", 0x0430e400))}
SVE_LENGTH_FORMS.update(SVE_LANE_UPDATES)
SVE_PREDICATE_FORMS = {"ptrue_p_s_": 0x2518e000, "ptrues_p_s_": 0x2519e000,
                       "pfalse_p_": 0x2518e400}
SVE_PREDICATE_READ_FORMS = {"ptest__p_p_": (0x2550c000, "scalable_predicate_test"),
                            "cntp_r_p_p_": (0x25208000, "scalable_predicate_count")}
SVE_PREDICATE_LOGIC_FORMS = {
    mnemonic + ("s" if flags else "") + ("_p_p_pp_" if mnemonic=="sel" else "_p_p_pp_z"):
        (base | (flags << 22), "scalable_predicate_logic_flags" if flags else "scalable_predicate_logic")
    for base, mnemonic in ((0x25004000, "and"), (0x25004010, "bic"), (0x25004200, "eor"), (0x25004210, "sel"),
                           (0x25804000, "orr"), (0x25804010, "orn"), (0x25804200, "nor"), (0x25804210, "nand"))
    for flags in ((False,) if mnemonic=="sel" else (False,True))}
SVE_PREDICATE_PERMUTE_FORMS = {f"{kind}{part + 1}_p_pp_": base | (part << 10)
                              for kind, base in (("zip",0x05204000),("uzp",0x05204800),("trn",0x05205000))
                              for part in (0,1)}
SVE_PREDICATE_MEMORY_FORMS = {"ldr_p_bi_": 0x85800000, "str_p_bi_": 0xe5800000}
SVE_PREDICATE_CPUS = {"a64fx": [512], "neoverse-v1": [256], "neoverse-n2": [128]}
SVE_UZP_ORACLE_LIMITS = {"max": {640,768,896,1664,1792,1920}}


def scalable_predicate_scope(name):
    return "scalable_predicate_flags" if name == "ptrues_p_s_" else "scalable_predicate_init"


PROBES = {
    "sve_count.le": "native_sve_length_test",
    "sve_count.be": "native_sve_length_test",
    "sve_predicate.le": "native_sve_predicate_test",
    "sve_predicate.be": "native_sve_predicate_test",
    "sve_predicate_reads.le": "native_sve_predicate_reads_test",
    "sve_predicate_reads.be": "native_sve_predicate_reads_test",
    "sve_predicate_logic.le": "native_sve_predicate_logic_test",
    "sve_predicate_logic.be": "native_sve_predicate_logic_test",
    "sve_predicate_permute.le": "native_sve_predicate_permute_test",
    "sve_predicate_permute.be": "native_sve_predicate_permute_test",
    "sve_predicate_memory.le": "native_sve_predicate_memory_test",
    "sve_predicate_memory.be": "native_sve_predicate_memory_test",
    "tag_block_fault.le": "native_memory_execution_test",
    "tag_block_fault.be": "native_memory_execution_test",
    "traps.le": "native_call_traps_test",
    "traps.be": "native_call_traps_test",
    "hint_state.le": "native_prefetch_execution_test",
    "hint_state.be": "native_prefetch_execution_test",
    "requests.o.le": "native_prefetch_execution_test",
    "requests.o.be": "native_prefetch_execution_test",
    "pairs.o.le": "native_atomic_pair_execution_test",
    "pairs.o.be": "native_atomic_pair_execution_test",
    "calls0.le": "native_call_execution_test",
    "calls0.be": "native_call_execution_test",
    "calls2.le": "native_call_execution_test",
    "calls2.be": "native_call_execution_test",
    "pc.le": "native_call_transfer_test",
    "pc.be": "native_call_transfer_test",
    "pointer.o.le": "native_call_execution_test",
    "pointer.o.be": "native_call_execution_test",
    "pointer_guest.le": "native_call_execution_test",
    "pointer_guest.be": "native_call_execution_test",
    "stack_link.o.le": "native_call_execution_test",
    "stack_link.o.be": "native_call_execution_test",
    "return_guest.le": "native_call_execution_test",
    "return_guest.be": "native_call_execution_test",
    "site_link.o.le": "native_call_execution_test",
    "site_link.o.be": "native_call_execution_test",
    "branch_auth.o.le": "native_call_execution_test",
    "branch_auth.o.be": "native_call_execution_test",
    "branch_guest.le": "native_call_execution_test",
    "branch_guest.be": "native_call_execution_test",
    "eret.o.le": "native_call_execution_test",
    "eret.o.be": "native_call_execution_test",
    "eret_controls.be": "native_call_execution_test",
    "eret_fault.le": "native_call_execution_test",
    "eret_fault.be": "native_call_execution_test",
    "system_return_fault.le": "native_call_execution_test",
    "system_return_fault.be": "native_call_execution_test",
    "pointer_controls.le": "native_call_execution_test",
    "pointer_controls.be": "native_call_execution_test",
    "site_link_controls.le": "native_call_execution_test",
    "site_link_controls.be": "native_call_execution_test",
    "modifier_controls.le": "native_call_execution_test",
    "modifier_controls.be": "native_call_execution_test",
    "system_access.o.le": "native_call_execution_test",
    "pointer_hints.le": "native_call_execution_test",
    "hint_guest.le": "native_call_execution_test",
    "services.le": "native_call_execution_test",
    "fallback.o.le": "native_call_execution_test",
    "system_controls.le": "native_call_execution_test",
    "plain_return.le": "native_call_execution_test",
    "eret_controls.le": "native_call_execution_test",
    "modifier.o.le": "native_call_execution_test",
    "modifier.o.be": "native_call_execution_test",
    "guarded_controls.le": "native_guarded_store_execution_test",
    "guarded_controls.be": "native_guarded_store_execution_test",
    "block_sequence.le": "native_memory_execution_test",
    "block_sequence.be": "native_memory_execution_test",
    "block_controls.le": "native_memory_execution_test",
    "block_controls.be": "native_memory_execution_test",
    "guarded_fault.le": "native_guarded_store_execution_test",
    "guarded_fault.be": "native_guarded_store_execution_test",
    "guarded.o.le": "native_guarded_store_execution_test",
    "guarded.o.be": "native_guarded_store_execution_test",
    "block.o.le": "native_memory_execution_test",
    "block.o.be": "native_memory_execution_test",
    "tag_mapping.le": "native_memory_execution_test",
    "tag_mapping.be": "native_memory_execution_test",
    "tag_blocks.le": "native_memory_execution_test",
    "tag_blocks.be": "native_memory_execution_test",
    "tags.o.le": "native_memory_execution_test",
    "tags.o.be": "native_memory_execution_test",
    "auth_load.o.le": "native_memory_execution_test",
    "load_guest.le": "native_memory_execution_test",
    "auth_load.o.be": "native_memory_execution_test",
    "load_guest.be": "native_memory_execution_test",
    "integer.o.le": "native_elf_cli_test",
    "integer.o.be": "native_elf_cli_test",
    "cpa.o.le": "native_elf_cli_test",
    "cpa.o.be": "native_elf_cli_test",
    "cpa_sequence.le": "native_elf_cli_test",
    "cpa_sequence.be": "native_elf_cli_test",
    "tagged.o.le": "native_elf_cli_test",
    "tagged.o.be": "native_elf_cli_test",
    "direct.o.le": "native_elf_cli_test",
    "direct.o.be": "native_elf_cli_test",
    "compare_sequence.le": "native_elf_cli_test",
    "compare_sequence.be": "native_elf_cli_test",
    "absolute.o.le": "native_vector_execution_test",
    "fp8.o.le": "native_vector_execution_test",
    "products.o.le": "native_vector_execution_test",
    "half_dot.o.le": "native_vector_execution_test",
    "f16mm.o.le": "native_vector_execution_test",
    "f16f32mm.o.le": "native_vector_execution_test",
    "bfloat.o.le": "native_vector_execution_test",
    "bfloat.o.be": "native_vector_execution_test",
    "lookup.o.le": "native_vector_execution_test",
    "transforms.o.le": "native_vector_execution_test",
    "packed.o.le": "native_vector_execution_test",
    "mixed.o.le": "native_floating_execution_test",
    "mixed.o.be": "native_floating_execution_test",
    "floating.o.le": "native_floating_execution_test",
    "floating.o.be": "native_floating_execution_test",
    "lsfe.o.le": "native_memory_execution_test",
    "lsfe.o.be": "native_memory_execution_test",
    "rcpc3.o.le": "native_ordered_memory_test",
    "rcpc3.o.be": "native_ordered_memory_test",
    "rcpc3_sequence.le": "native_ordered_memory_test",
    "rcpc3_sequence.be": "native_ordered_memory_test",
    "lscp_sequence.le": "native_ordered_memory_test",
    "lscp_sequence.be": "native_ordered_memory_test",
    "rcpc3_data.le": "native_ordered_memory_test",
    "rcpc3_data.be": "native_ordered_memory_test",
    "lscp_data.le": "native_ordered_memory_test",
    "lscp_data.be": "native_ordered_memory_test",
    "lscp.o.le": "native_ordered_memory_test",
    "lscp.o.be": "native_ordered_memory_test",
    "lsui.o.le": "native_unprivileged_execution_test",
    "lsui.o.be": "native_unprivileged_execution_test",
    "accessible.le": "native_unprivileged_execution_test",
    "accessible.be": "native_unprivileged_execution_test",
    "privilege.le": "native_unprivileged_execution_test",
    "privilege.be": "native_unprivileged_execution_test",
    "bulk.o.le": "native_bulk_execution_test",
    "bulk.o.be": "native_bulk_execution_test",
    "stages.le": "native_bulk_execution_test",
    "stages.be": "native_bulk_execution_test",
    "checked_sequence.le": "native_memory_execution_test",
    "checked_sequence.be": "native_memory_execution_test",
    "checked.o.le": "native_memory_execution_test",
    "checked.o.be": "native_memory_execution_test",
    "descriptors.le": "native_memory_execution_test",
    "descriptors.be": "native_memory_execution_test",
    "memory.o.le": "native_memory_execution_test",
    "transfers.o.le": "native_memory_execution_test",
    "transfers.o.be": "native_memory_execution_test",
    "structures.o.le": "native_structure_execution_test",
    "structures.o.be": "native_structure_big_endian_test",
}


def field_bits(box, digits):
    require(len(digits) == int(box.get("width", 1)), digits)
    shift = int(box.attrib["hibit"]) + 1 - len(digits)
    return (int("".join("0" if c == "x" else "1" for c in digits), 2) << shift,
            int(digits.replace("x", "0"), 2) << shift)


def exclusions(diagram, form):
    for box in diagram.findall("box") + form.findall("box"):
        constraint = re.fullmatch(r"!= ([01x]+)", box.get("constraint", ""))
        if constraint:
            yield field_bits(box, constraint[1])
    # A field inequality is independently necessary only in a flat AND.
    # Split neither disjunctions nor nested or negated predicates.
    terms = form.get("bitdiffs", "").split(" && ")
    if all(re.fullmatch(r"\w+ (?:==|!=) [01x]+", term) for term in terms):
        fields = {box.get("name"): box for box in diagram.findall("box")}
        for term in terms:
            name, operator, digits = term.split()
            if operator == "!=" and name in fields:
                yield field_bits(fields[name], digits)
    # A negated conjunction excludes each joint pattern, not each field.
    joint = re.fullmatch(r"!\((\w+) == ([01x]+) && (\w+) IN \{([01x]+(?:, [01x]+)*)\}\)",
                         form.get("bitdiffs", ""))
    if joint:
        fields = {box.get("name"): box for box in diagram.findall("box")}
        mask, bits = field_bits(fields[joint[1]], joint[2])
        for digits in joint[4].split(", "):
            other, value = field_bits(fields[joint[3]], digits)
            require(not mask & other, form.get("name"))
            yield mask | other, bits | value


def pattern(group, form):
    # Fixed fields shared by an instruction class plus its encoding selectors.
    # Uninterpreted field constraints stay wildcarded. This can lose a match
    # to ambiguity, but cannot turn an ambiguous word into a unique hit.
    mask = value = 0
    diagram = group.find("regdiagram")
    require(diagram is not None, form.get("name"))
    for box in diagram.findall("box") + form.findall("box"):
        high = int(box.attrib["hibit"])
        pos = high + 1
        for cell in box:
            width = int(cell.get("colspan", 1))
            pos -= width
            require(0 <= pos <= high < 32, "invalid field")
            if cell.text not in ("0", "1"):
                continue
            require(width == 1, "unexpected fixed field")
            bit = int(cell.text) << pos
            require(not ((value ^ bit) & mask & (1 << pos)), form.get("name"))
            mask |= 1 << pos
            value |= bit
        require(pos == high + 1 - int(box.get("width", 1)), "field width")
    return mask, value, tuple(exclusions(diagram, form))


def catalog(documents, patterns=None):
    rows, aliases, index = {}, {}, {}
    multiplicity = Counter()
    reserved = set()
    for filename, root in documents:
        if filename == "encodingindex.xml":
            for item in root.iter("tr"):
                name = item.get("encname")
                if not name:
                    continue
                if name.startswith("UNALLOCATED_"):
                    require(name not in reserved and not item.get("iformfile"), name)
                    reserved.add(name)
                    continue
                page = item.attrib["iformfile"]
                require(index.setdefault(name, page) == page, name)
                multiplicity[name] += 1
            continue
        if root.tag != "instructionsection" or root.get("type") == "pseudocode":
            continue
        require(root.findtext("commit_id") == RELEASE + "_rel", filename)
        require(root.get("type") in ("instruction", "alias"), filename)
        for group in root.findall("classes/iclass"):
            for form in group.findall("encoding"):
                name = form.attrib["name"]
                require(name not in rows and name not in aliases, name)
                if root.get("type") == "alias":
                    link = form.find("equivalent_to/asmtemplate/a")
                    require(link is not None, name)
                    aliases[name] = link.attrib["href"]
                    continue
                if patterns is not None:
                    patterns[name] = pattern(group, form)
                fields = {d.attrib["key"]: d.attrib["value"]
                          for d in form.findall("docvars/docvar")}
                variants = (group.findall("arch_variants/arch_variant") +
                            form.findall("arch_variants/arch_variant"))
                require(len(variants) <= 1 and fields["isa"] == "A64", name)
                variant = variants[0] if variants else {}
                rows[name] = dict(page=filename, mnemonic=fields["mnemonic"],
                                  group=fields["instr-class"],
                                  revision=variant.get("name", "unspecified"),
                                  features=variant.get("feature", "unspecified"),
                                  aliases=[])
    require({k: n for k, n in multiplicity.items() if n > 1} ==
            {"MSR_SI_pstate": 3}, "unexpected encoding index repetitions")
    require({k: v["page"] for k, v in rows.items()} == index, "index mismatch")
    for alias, link in aliases.items():
        page, _, target = link.partition("#")
        require(target in rows and rows[target]["page"] == page, link)
        rows[target]["aliases"].append(alias)
    return rows, reserved


def load_spec(path, patterns=None):
    with path.open("rb") as stream:
        digest = hashlib.sha256()
        for part in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(part)
        require(digest.hexdigest() == DIGEST, "unexpected Arm release or file digest")
        stream.seek(0)
        with tarfile.open(fileobj=stream, mode="r|gz") as archive:
            rows, reserved = catalog((
                (member.name[len(PREFIX):], ET.parse(archive.extractfile(member)).getroot())
                for member in archive if member.isfile() and
                member.name.startswith(PREFIX) and member.name.endswith(".xml")), patterns)
    counts = len(rows), sum(len(r["aliases"]) for r in rows.values()), len(reserved)
    require(counts == (4331, 291, 792), counts)
    return rows, sorted(reserved)


def runtime_kind(probe):
    scope = probe.get("scope")
    if scope in FAULT_SCOPES:
        return "fault_only"
    if scope=="synchronous_trap":
        return "expected_trap"
    if scope=="preserved_hint_state":
        return "hint_state"
    if scope=="architectural_snapshot":
        return "snapshot"
    return "observed"


def runtime_pair_key(p):
    runtime = p["runtime"]
    # The same function can move when other probes are inserted.
    # Never match a body digest to a legacy positional identity.
    site = ("case", p["case_id"]) if "case_id" in p else ("probe", p["probe"])
    contract = {k:v for k,v in runtime.items() if k != "cpus"}
    if "version" in contract:
        emulator = "qemu-aarch64_be" if p["byte_order"] == "be" else "qemu-aarch64"
        require(contract["version"].startswith(emulator + " version "), p)
        contract["version"] = contract["version"][len(emulator):]
    return (runtime_kind(p), p["test"], site, p["word"], p["oracle"],
           p.get("scope"), p.get("disabled"), p["executions"],
           json.dumps(contract, sort_keys=True))


def paired_general_runtimes(probes):
    # Never pair a smaller sample or a different observation contract with
    # the same machine word. Emulator names differ between data orders.
    orders = defaultdict(set)
    for p in probes:
        runtime = p.get("runtime",{})
        if runtime.get("environment")=="linux-user" and "max" in runtime.get("cpus",[]):
            orders[runtime_pair_key(p)].add(p["byte_order"])
    return {key[0] for key,modes in orders.items() if modes=={"le","be"}}, bool(orders)


def general_runtime_class(probes):
    paired, has_runtime = paired_general_runtimes(probes)
    for kind in ("observed","expected_trap","hint_state","fault_only","snapshot"):
        if kind in paired:
            return kind
    if has_runtime:
        return "unpaired"
    # A single unavailable form cannot stand in for other operand variants.
    availability = {p["native_available"] for p in probes if "native_available" in p}
    if availability == {False}:
        return "extension_unavailable"
    oracles = {p["oracle"] for p in probes}
    for oracle in ("qemu","qemu_sequence","integer_model","callback"):
        if oracle in oracles:
            return "other_guest" if oracle=="qemu" else oracle
    return "unmeasured"


def report(rows, reserved, evidence, passed):
    require(evidence.keys() <= rows.keys(), "unknown or alias evidence key")
    groups = defaultdict(Counter)
    general = defaultdict(lambda:defaultdict(list))
    for name, row in sorted(rows.items()):
        tests = evidence.get(name, {})
        require(tests.keys() <= set(STAGES), name)
        observed = {stage: test for stage, test in tests.items() if test in passed}
        gaps = [stage for stage in STAGES if stage not in observed]
        status = "unverified" if not observed else "partial" if gaps else "verified"
        row.update(status=status, evidence=observed, gaps=gaps)
        # One count per encoding and observed CPU/data-order combination.
        # This is separate from complete runtime-state coverage.
        profiles = set()
        probes = [p for p in row.get("probes",[]) if p.get("test") in passed]
        if row["group"]=="general":
            category = general_runtime_class(probes)
            general[category][row["features"]].append(name)
        for p in probes:
            if "runtime" not in p:
                continue
            prefix = runtime_kind(p)
            for cpu in p["runtime"].get("cpus",[]):
                profiles.add(f"{prefix}/{p['runtime']['environment']}/{cpu}/{p['byte_order']}")
        for axis in ("group", "revision", "features"):
            bucket = groups[axis + "=" + row[axis]]
            bucket["forms"] += 1
            bucket[status] += 1
            bucket.update(observed.keys())
            if row.get("decoder_profiles") and "native_arm64_test" in passed:
                bucket["profile_checked_forms"] += 1
                bucket["profile_checks"] += len(row["decoder_profiles"])
            bucket.update(profiles)
    for bucket in groups.values():
        bucket["verified_fraction"] = bucket["verified"] / bucket["forms"]
    counts = {kind:sum(map(len,features.values())) for kind,features in general.items()}
    require(sum(counts.values())==groups.get("group=general",{}).get("forms",0),
            "incomplete general runtime inventory")
    return dict(release=RELEASE, sha256=DIGEST, forms=rows, groups=groups,
                general_linux_user_max=dict(counts=counts,by_feature=general),
                unallocated=reserved)


REFERENCE_SEQUENCES = {
    "cpa_sequence.le": "FEAT_CPA",
    "cpa_sequence.be": "FEAT_CPA",
    "compare_sequence.le": "FEAT_CMPBR",
    "compare_sequence.be": "FEAT_CMPBR",
    "half_dot.o.le": "FEAT_F16F32DOT",
    "f16mm.o.le": "FEAT_F16MM",
    "f16f32mm.o.le": "FEAT_F16F32MM",
    "mixed.o.le": "FEAT_FPRCVT",
    "mixed.o.be": "FEAT_FPRCVT",
    "lookup.o.le": "FEAT_AdvSIMD && FEAT_LUT",
    "absolute.o.le": "FEAT_AdvSIMD && FEAT_FAMINMAX",
}


FLOAT8_PRODUCTS = {"FEAT_FP8DOT2", "FEAT_FP8DOT4", "FEAT_FP8FMA",
                   "FEAT_F8F16MM", "FEAT_F8F32MM"}


def encoding_index(patterns):
    by_mask = defaultdict(lambda: defaultdict(list))
    for name, (mask, value, _) in patterns.items():
        by_mask[mask][value].append(name)

    def lookup(word):
        candidates = [name for mask, values in by_mask.items()
                      for name in values.get(word & mask, ())
                      if not any(word & excluded == bits
                                 for excluded, bits in patterns[name][2])]
        # Arm's HINT page covers the entire allocation space. Only
        # discard that fallback for a uniquely allocated hint.
        if len(candidates) == 2 and "HINT_HM_hints" in candidates and all(
                key.endswith("_hints") for key in candidates):
            candidates.remove("HINT_HM_hints")
        return candidates
    return lookup


def check_scalar_access(rows, evidence, lookup, words):
    families = {"ldst_regoff", "ldst_immpre", "ldst_immpost", "ldst_pos",
                "ldst_unscaled", "ldapstl_unscaled", "ldstpair_off", "ldstpair_pre",
                "ldstpair_post", "ldstnapair_offs", "ldstexclp", "ldstexclr",
                "ldstord", "memop", "loadlit"}
    gates = {"FEAT_LRCPC", "FEAT_LRCPC2", "FEAT_LOR"}
    expected = {name for name,row in rows.items()
                if row["group"]=="general" and name.startswith(("LD","ST"))
                and (row["features"]=="unspecified" or row["features"] in gates)
                and name.split("_",2)[-1] in families}
    seen = set()
    for word in words:
        matches = lookup(word)
        require(0 <= word < 2**32 and len(matches)==1, ("scalar effect",word,matches))
        name = matches[0]
        require(name in expected and name not in seen, ("unexpected scalar effect",name))
        row = rows[name]
        literal = name.endswith("_loadlit")
        test = "native_call_execution_test" if literal else "native_memory_execution_test"
        require(any(p["test"]==test and p["oracle"]=="qemu" and p["executions"]>0
                    for p in row.get("probes",[])), ("missing scalar execution",name))
        seen.add(name)
        evidence[name]["effects"] = "native_arm64_test"
        # Literal-load refusals are checked separately with the PC context.
        if not literal:
            evidence[name]["negative"] = "native_arm64_test"
        if row["features"] in gates:
            evidence[name]["feature_gate"] = "native_arm64_test"
    require(seen==expected, ("missing scalar effects",sorted(expected-seen)))


INTEGER_EFFECT_TEST = "native_integer_effects_test"


def check_integer_effects(rows, evidence, lookup, lines):
    families = {"dp_1src", "dp_2src", "dp_3src", "addsub_carry", "addsub_ext",
                "addsub_imm", "addsub_shift", "log_imm", "log_shift", "bitfield",
                "condcmp_reg", "condcmp_imm", "condsel", "extract", "movewide",
                "minmax_imm", "pcreladdr", "branch_reg", "branch_imm", "condbranch",
                "compbranch", "testbranch", "regs", "imm", "rmif", "setf"}
    gates = {"unspecified":"-", "FEAT_CMPBR":"requires_cmpbr", "FEAT_HBC":"requires_hbc",
             "FEAT_CSSC":"requires_cssc", "FEAT_CRC32":"requires_crc",
             "FEAT_FlagM":"requires_flagm", "FEAT_FlagM2":"requires_flagm2",
             "FEAT_MTE":"requires_mte"}
    # IRG consumes random tag state and is checked by the allocation-tag suite.
    expected = {name for name,row in rows.items()
                if (row["group"]=="general" and row["features"] in gates
                    and name.split("_",2)[-1] in families and name!="IRG_64I_dp_2src")
                or name in ("CFINV_M_pstate","AXFLAG_M_pstate","XAFLAG_M_pstate")}
    variants = defaultdict(set)
    for line in lines:
        raw, gate, invalid = line.split()
        word, invalid = int(raw), int(invalid)
        matches = lookup(word)
        require(0 <= word < 2**32 and len(matches)==1, ("integer effect",word,matches))
        name = matches[0]
        require(name in expected and 0 <= invalid < 2**32 and invalid!=word,name)
        row = rows[name]
        require(gate==gates[row["features"]], (name,gate))
        oracle = "integer_model" if row["features"]=="FEAT_CMPBR" else "qemu"
        require(any(p["oracle"]==oracle and p["executions"]>0 and
                    (p["disabled"] or "-")==gate for p in row.get("probes",[])),
                ("missing integer execution",name))
        variant = "ordinary"
        if name.endswith("_condbranch") and (word & 15) >= 14:
            variant = "al" if word & 1 == 0 else "nv"
        if (name.startswith(("ADD_", "SUB_")) and name.endswith(("addsub_imm", "addsub_ext"))
                and word & 31 == 31):
            variant = "adjust_sp" if (word >> 5) & 31 == 31 else "set_sp"
        require(variant not in variants[name], ("duplicate integer variant",name,variant))
        variants[name].add(variant)
        evidence[name]["effects"] = INTEGER_EFFECT_TEST
        if invalid or gate!="-":
            evidence[name].setdefault("negative", INTEGER_EFFECT_TEST)
    require(variants.keys()==expected, ("missing integer effects",sorted(expected-variants.keys())))
    for name,seen in variants.items():
        required = {"ordinary"}
        if name.endswith("_condbranch"):
            required.update(("al","nv"))
        if name.startswith(("ADD_", "SUB_")) and name.endswith(("addsub_imm", "addsub_ext")):
            required.update(("adjust_sp","set_sp"))
        require(seen==required, ("integer variants",name,seen))


RECOVERY_BOUNDARY_TEST = "native_recovery_boundaries_test"


def check_recovery_boundaries(rows, evidence, lookup, lines):
    # These are valid instructions. The failing precondition belongs to
    # control recovery or the calling convention, not the instruction decoder.
    expected = {}
    for name,row in rows.items():
        if row["group"]!="general" or row["features"]!="unspecified":
            continue
        family = name.split("_",2)[-1]
        if family=="addsub_imm":
            expected[name] = {"preserved_register_modified"}
        elif family in ("pcreladdr","loadlit") and row["mnemonic"]!="PRFM":
            expected[name] = {"unverified_pc_address","invalid_pc_address"}
        elif family=="branch_imm" and row["mnemonic"]=="BL":
            expected[name] = {"unresolved_call_target","invalid_call_fixup"}
        elif family in ("branch_imm","condbranch","compbranch","testbranch"):
            expected[name] = {"external_target","control_enters_data"}
    seen = defaultdict(dict)
    for line in lines:
        raw,reason = line.split()
        word = int(raw)
        matches = lookup(word)
        require(0 <= word < 2**32 and len(matches)==1, ("recovery boundary",line,matches))
        name = matches[0]
        require(reason in expected.get(name,()) and reason not in seen[name], (name,line))
        seen[name][reason] = word
    for name,reasons in expected.items():
        require(seen[name].keys()==reasons, ("missing recovery boundary",name,reasons-seen[name].keys()))
        require(any(p["oracle"]=="qemu" and p["executions"]>0
                    for p in rows[name].get("probes",[])), ("missing execution",name))
        rows[name]["recovery_checks"] = [
            dict(test=RECOVERY_BOUNDARY_TEST,word=word,reason=reason,
                 stage="calling_convention" if reason=="preserved_register_modified" else "control")
            for reason,word in sorted(seen[name].items())]
        evidence[name].setdefault("negative",RECOVERY_BOUNDARY_TEST)


def link_probes(rows, patterns, directory, *, scalar_words=None, integer_lines=None,
                boundary_lines=None):
    lookup = encoding_index(patterns)
    evidence = {name: dict(stages) for name, stages in EVIDENCE.items()}
    unmatched = []
    objects = dict(PROBES)
    for order in ("le","be"):
        for stem, test in (("mixed","native_floating_execution_test"),
                           ("compare","native_elf_cli_test"), ("cpa","native_elf_cli_test"),
                           ("lscp","native_ordered_memory_test"),
                           ("rcpc3","native_ordered_memory_test"), ("lsui","native_unprivileged_execution_test"),
                           ("checked","native_memory_execution_test")):
            if (directory / f"{stem}_guest.{order}.json").is_file():
                objects[stem+"_guest."+order] = test
    for obj, test in objects.items():
        cases = json.loads((directory / (obj + ".json")).read_text())
        require(cases, obj)
        seen = set()
        for case in cases:
            word = case["word"]
            require(0 <= word < 2**32 and case["executions"] > 0, case)
            require(obj.endswith("." + case["byte_order"]), case)
            floating_atomic = obj in ("lsfe.o.le", "lsfe.o.be")
            ordered_pair = obj in ("lscp.o.le", "lscp.o.be")
            rcpc3 = obj in ("rcpc3.o.le", "rcpc3.o.be")
            bulk = obj in ("bulk.o.le","bulk.o.be")
            checked = obj in ("checked.o.le", "checked.o.be")
            pointer = obj in ("pointer.o.le", "pointer.o.be", "auth_load.o.le", "auth_load.o.be",
                              "stack_link.o.le", "stack_link.o.be", "site_link.o.le", "site_link.o.be",
                              "modifier.o.le", "modifier.o.be",
                              "branch_auth.o.le", "branch_auth.o.be", "eret.o.le", "eret.o.be")
            tags = obj in ("tags.o.le", "tags.o.be")
            block = obj in ("block.o.le", "block.o.be")
            guarded = obj in ("guarded.o.le", "guarded.o.be")
            callback = (obj in ("system_controls.le","services.le","system_access.o.le","pointer_hints.le") or guarded or block or
                        tags or pointer or checked or bulk or
                        floating_atomic or ordered_pair or rcpc3 or
                        obj in ("lsui.o.le", "lsui.o.be"))
            accessible = obj in ("accessible.le", "accessible.be")
            block_sequence = obj.startswith("block_sequence.")
            descriptor_sequence = obj.startswith("checked_sequence.")
            ordered_sequence = obj.startswith(("lscp_sequence.","rcpc3_sequence."))
            sequence = REFERENCE_SEQUENCES.get(obj)
            numeric = obj in ("fp8.o.le","products.o.le")
            allowed = (("numeric_model",) if numeric else ("callback",) if callback
                       else ("qemu_sequence",) if sequence or accessible or ordered_sequence or descriptor_sequence or block_sequence
                       else ("qemu", "integer_model"))
            require(case["oracle"] in allowed, case)
            require(case["probe"] not in seen, case)
            seen.add(case["probe"])
            if "case_id" in case:
                require(re.fullmatch(r"[0-9a-f]{64}", case["case_id"]), case)
            candidates = lookup(word)
            if len(candidates) != 1:
                unmatched.append(dict(case, test=test, candidates=candidates))
                continue
            name = candidates[0]
            runtime_object = obj.rsplit(".",1)[0] in {
                "integer.o", "transfers.o", "stages", "pairs.o", "tag_mapping", "tagged.o",
                "sve_count", "sve_predicate", "sve_predicate_reads", "sve_predicate_logic", "sve_predicate_permute",
                "sve_predicate_memory",
                "eret_fault", "system_return_fault", "mixed_guest", "bfloat.o", "floating.o", "structures.o",
                "cpa_guest", "checked_guest", "rcpc3_guest", "lscp_guest", "lsui_guest", "compare_guest", "traps", "hint_state", "guarded_fault", "tag_block_fault", "calls0", "calls2", "pc", "pointer_guest", "load_guest", "branch_guest", "return_guest"}
            require(("runtime" in case)==runtime_object, (obj,case))
            if "transfer" in case:
                require(obj in ("floating.o.le","floating.o.be"), case)
                operation = rows[name]["mnemonic"]
                direction = case["transfer"]
                require((direction == "to_integer" and
                         re.fullmatch(r"F(?:CVT[NPMZA][SU]|JCVTZS)", operation)) or
                        (direction == "from_integer" and operation in ("SCVTF", "UCVTF")),
                        (operation, case))
            # Register/memory equality cannot observe event delivery,
            # speculation, ordering or the exclusive monitor itself.
            state_only = name.endswith(("_hints", "_barriers")) and name != "NOP_HI_hints"
            if obj.rsplit(".",1)[0] in ("pointer_controls","site_link_controls","modifier_controls"):
                require(rows[name]["features"]=="FEAT_PAuth_LR" and
                        case["oracle"]=="integer_model", (name,case))
                case["scope"] = "dual_modifier_control"
            elif obj=="system_access.o.le":
                require(rows[name]["group"]=="system",name)
                case["scope"] = "system_access"
            elif obj in ("pointer_hints.le","hint_guest.le"):
                require(name.endswith("_HI_hints") and rows[name]["features"] ==
                        ("FEAT_PAuth_LR" if name=="PACM_HI_hints" else "FEAT_PAuth"),name)
                case["scope"] = "pointer_hint_callback" if callback else "pointer_hint_guest"
                state_only = callback
            elif obj=="services.le":
                require(name.endswith("_exception"),name)
                case["scope"] = "environment_callback"
            elif obj=="fallback.o.le":
                require(name in ("HINT_HM_hints","CHKFEAT_HF_hints") and
                        case["oracle"]=="integer_model",name)
                case["scope"] = "hint_registers"
                state_only = False
            elif obj in ("system_controls.le","plain_return.le"):
                require(name in SYSTEM_CONTROLS,(name,case))
                case["scope"] = "host_callback" if callback else "exception_return_routing"
            elif obj.startswith(("eret_fault.","system_return_fault.")):
                names = (("ERETAA_64E_branch_reg","ERETAB_64E_branch_reg") if obj.startswith("eret_fault.")
                         else ("ERET_64E_branch_reg","DRPS_64E_branch_reg"))
                require(name in names and case["oracle"]=="qemu", (obj,name,case))
                case["scope"] = "exception_return_fault"
            elif obj in ("eret_controls.le","eret_controls.be"):
                require(name in ("ERETAA_64E_branch_reg","ERETAB_64E_branch_reg") and
                        case["oracle"]=="integer_model", (name,case))
                case["scope"] = "exception_return_routing"
            elif obj.startswith("structures.o."):
                case["scope"] = "structure_guest"
            elif obj.startswith(("floating.o.","bfloat.o.")):
                case["scope"] = "bfloat_guest" if obj.startswith("bfloat.") else "floating_guest"
            elif obj.startswith("mixed_guest."):
                require(rows[name]["features"]=="FEAT_FPRCVT" and case["oracle"]=="qemu",(name,case))
                case["scope"] = "mixed_conversion_guest"
            elif obj.startswith("cpa_guest."):
                require(rows[name]["features"]=="FEAT_CPA" and case["oracle"]=="qemu",(name,case))
                case["scope"] = "pointer_arithmetic_guest"
            elif obj.startswith("sve_predicate_memory."):
                require(name in SVE_PREDICATE_MEMORY_FORMS and rows[name]["features"]=="FEAT_SVE || FEAT_SME"
                        and case["oracle"]=="qemu", (name,case))
                case["scope"] = "scalable_predicate_memory"
            elif obj.startswith("sve_predicate_permute."):
                require(name in SVE_PREDICATE_PERMUTE_FORMS and rows[name]["features"]=="FEAT_SVE || FEAT_SME"
                        and case["oracle"]=="qemu", (name,case))
                case["scope"] = "scalable_predicate_permute"
            elif obj.startswith(("sve_predicate_reads.", "sve_predicate_logic.")):
                forms = (SVE_PREDICATE_READ_FORMS if obj.startswith("sve_predicate_reads.")
                         else SVE_PREDICATE_LOGIC_FORMS)
                require(name in forms and rows[name]["features"]=="FEAT_SVE || FEAT_SME"
                        and case["oracle"]=="qemu", (name,case))
                case["scope"] = forms[name][1]
            elif obj.startswith(("sve_count.", "sve_predicate.")):
                predicate = obj.startswith("sve_predicate.")
                require(name in (SVE_PREDICATE_FORMS if predicate else SVE_LENGTH_FORMS)
                        and rows[name]["features"]=="FEAT_SVE || FEAT_SME"
                        and case["oracle"]=="qemu", (name,case))
                case["scope"] = scalable_predicate_scope(name) if predicate else "scalable_length_query"
            elif obj in ("compare_guest.le","compare_guest.be"):
                require(rows[name]["features"]=="FEAT_CMPBR" and case["oracle"]=="qemu",(name,case))
                case["scope"] = "compare_branch_guest"
            elif obj in ("guarded_fault.le","guarded_fault.be"):
                require(name in ("GCSSTR_64_ldst_gcs","GCSSTTR_64_ldst_gcs") and
                        case["oracle"]=="qemu",(name,case))
                case["scope"] = "guarded_store_fault"
            elif obj in ("traps.le","traps.be"):
                require(name in ("UDF_only_perm_undef","BRK_EX_exception"), (name,case))
                case["scope"] = "synchronous_trap"
            elif obj in ("hint_state.le","hint_state.be"):
                require(rows[name]["mnemonic"] in ("PRFM","PRFUM","RPRFM"), (name,case))
                case["scope"] = "preserved_hint_state"
                state_only = True
            elif obj in ("requests.o.le", "requests.o.be"):
                require(rows[name]["mnemonic"] in ("PRFM","PRFUM","RPRFM") and
                        case["oracle"]=="integer_model", (name,case))
                case["scope"] = "prefetch_request"
            elif obj in ("tag_block_fault.le", "tag_block_fault.be"):
                require(rows[name]["features"]=="FEAT_MTE2" and case["oracle"]=="qemu",
                        (name,case))
                case["scope"] = "tag_block_fault"
            elif obj in ("tag_blocks.le", "tag_blocks.be"):
                require(rows[name]["features"]=="FEAT_MTE2" and case["oracle"]=="integer_model",
                        (name,case))
                case["scope"] = "packed_tags_and_fault_prefixes"
            elif block_sequence:
                require(rows[name]["features"] in ("FEAT_LS64","FEAT_LS64_V","FEAT_LS64_ACCDATA"),(name,case))
                case["scope"] = "block_registers_and_bytes"
                state_only = True
            elif obj in ("guarded_controls.le", "guarded_controls.be",
                       "block_controls.le", "block_controls.be"):
                gcs = obj.startswith("guarded_controls.")
                features = ("FEAT_GCS",) if gcs else ("FEAT_LS64", "FEAT_LS64_V", "FEAT_LS64_ACCDATA")
                require(rows[name]["features"] in features and case["oracle"]=="integer_model",
                        (name,case))
                case["scope"] = "guarded_store_routing" if gcs else "block_transfer_routing"
            elif obj.startswith("lsui_guest."):
                require("FEAT_LSUI" in rows[name]["features"] and case["oracle"]=="qemu", (name,case))
                case["scope"] = "accessible_guest"
            elif ordered_sequence or obj.startswith(("lscp_guest.","rcpc3_guest.")):
                feature = "FEAT_LSCP" if obj.startswith("lscp") else "FEAT_LRCPC3"
                require(feature in rows[name]["features"],(name,case))
                case["scope"] = "ordered_reference" if ordered_sequence else "ordered_guest"
                state_only = ordered_sequence
            elif obj in ("lscp_data.le", "lscp_data.be", "rcpc3_data.le", "rcpc3_data.be"):
                feature = "FEAT_LSCP" if obj.startswith("lscp") else "FEAT_LRCPC3"
                require(feature in rows[name]["features"] and case["oracle"] == "integer_model",
                        (name, case))
                case["scope"] = "ordered_data_and_writeback"
            elif obj in ("privilege.le", "privilege.be"):
                require("FEAT_LSUI" in rows[name]["features"] and
                        case["oracle"] == "integer_model", (name, case))
                case["scope"] = "modeled_privilege_and_data"
            elif descriptor_sequence or obj.startswith("checked_guest."):
                require(rows[name]["features"] in ("FEAT_THE","FEAT_D128 && FEAT_THE"), (name,case))
                case["scope"] = "descriptor_reference" if descriptor_sequence else "descriptor_guest"
                state_only = descriptor_sequence
            elif obj in ("descriptors.le", "descriptors.be"):
                require(rows[name]["features"] in ("FEAT_THE", "FEAT_D128 && FEAT_THE")
                        and case["oracle"] == "integer_model", (name, case))
                case["scope"] = "descriptor_data_and_flags"
            elif numeric:
                allowed_features = FLOAT8_PRODUCTS if obj == "products.o.le" else {"FEAT_FP8"}
                require(rows[name]["features"] in allowed_features, (name,case))
                case["scope"] = "independent_numeric_model"
            elif obj.rsplit(".",1)[0] in ("load_guest","branch_guest","return_guest"):
                require(rows[name]["features"] == "FEAT_PAuth" and case["oracle"] == "qemu",
                        (name,case))
                case["scope"] = obj.split(".")[0]
                # Only the signed-link sequences observe the effect of
                # these HINT encodings on LR and successful return.
                if obj in ("return_guest.le","return_guest.be"):
                    state_only = False
            elif obj == "transforms.o.le":
                require("_crypto" in name and case["oracle"]=="qemu", (name,case))
                case["scope"] = "vector_intrinsic"
            elif obj in ("pointer_guest.le","pointer_guest.be"):
                require(rows[name]["features"] == "FEAT_PAuth" and case["oracle"] == "qemu"
                        and name.endswith(("_dp_1src","_dp_2src")), (name,case))
                case["scope"] = "same_process_registers"
            elif obj in ("tagged.o.le","tagged.o.be"):
                require(name in ("ADDG_64_addsub_immtags","SUBG_64_addsub_immtags"), (name,case))
                case["scope"] = "tagged_offset_masks"
            elif obj in ("tag_mapping.le", "tag_mapping.be"):
                require(rows[name]["features"] == "FEAT_MTE" and case["oracle"] == "qemu",
                        (name,case))
                case["scope"] = "user_allocation_tags_data_registers"
            elif obj in ("stages.le","stages.be"):
                require("FEAT_MOPS" in rows[name]["features"] and case["oracle"] == "qemu",
                        (name,case))
                case["scope"] = "stage_registers_sequence_memory"
            elif callback:
                features = rows[name]["features"]
                expected = "FEAT_LSFE" if floating_atomic else "FEAT_LSCP" if ordered_pair else None
                if guarded:
                    require(features == "FEAT_GCS", (name,case))
                elif block:
                    require(features in ("FEAT_LS64", "FEAT_LS64_V", "FEAT_LS64_ACCDATA"), (name, case))
                elif tags:
                    require(features in ("FEAT_MTE", "FEAT_MTE2"), (name, case))
                elif pointer:
                    require(features in ("FEAT_PAuth", "FEAT_PAuth_LR"), (name, case))
                elif rcpc3:
                    require("FEAT_LRCPC3" in features, (name,case))
                elif checked:
                    require(features in ("FEAT_THE", "FEAT_D128 && FEAT_THE"), (name, case))
                elif bulk:
                    require(features in ("FEAT_MOPS", "FEAT_MOPS && FEAT_MTE"), (name, case))
                else:
                    require(features == expected if expected else "FEAT_LSUI" in features,
                            (name, case))
                case["scope"] = "host_callback"
            elif accessible:
                require("FEAT_LSUI" in rows[name]["features"], (name,case))
                case["scope"] = "accessible_memory_sequence"
            elif sequence:
                require(rows[name]["features"] == sequence, (name, case))
                case["scope"] = "equivalent_sequence"
            elif state_only:
                case["scope"] = "architectural_snapshot"
            rows[name].setdefault("probes", []).append(dict(case, test=test))
            stages = evidence.setdefault(name, {})
            if name in ("SUBP_64S_dp_2src", "SUBPS_64S_dp_2src", "GMI_64G_dp_2src"):
                stages["negative"] = "native_arm64_test"
            if numeric:
                stages["negative"] = stages["effects"] = "native_arm64_test"
            if obj in ("cpa.o.le","cpa.o.be"):
                require(rows[name]["features"]=="FEAT_CPA" and case["oracle"]=="integer_model",case)
                stages["negative"] = stages["effects"] = "native_arm64_test"
            if obj in ("tagged.o.le","tagged.o.be"):
                require(name in ("ADDG_64_addsub_immtags", "SUBG_64_addsub_immtags"), name)
                stages["negative"] = stages["effects"] = "native_arm64_test"
            if obj in ("bfloat.o.le","bfloat.o.be"):
                require(rows[name]["features"] == "FEAT_BF16" and case["oracle"] == "qemu", case)
                stages["negative"] = "native_arm64_test"
                stages["effects"] = test
            if obj=="system_access.o.le":
                stages["effects"] = "common_effects_test"
                if name not in ("SYS_CR_systeminstrs","SYSL_RC_systeminstrs"):
                    stages["negative"] = "native_arm64_test"
            elif obj in ("services.le","fallback.o.le"):
                stages["negative"] = "native_arm64_test"
                stages["effects"] = "common_effects_test" if name!="HINT_HM_hints" else "native_arm64_test"
                if not callback:
                    stages["execution"] = test
            elif obj=="system_controls.le":
                stages["effects"] = "common_effects_test"
                if case["disabled"] or name in ("ERET_64E_branch_reg","DRPS_64E_branch_reg",
                                                "WFE_HI_hints","WFI_HI_hints"):
                    stages["negative"] = test if case["disabled"] else "native_arm64_test"
            elif obj.startswith(("sve_count.", "sve_predicate.", "sve_predicate_reads.",
                                 "sve_predicate_logic.", "sve_predicate_permute.", "sve_predicate_memory.")):
                stages["execution"] = test
                stages["negative"] = stages["effects"] = "native_arm64_test"
            elif accessible:
                # Ordinary EL0 transfers cannot demonstrate LSUI permissions.
                stages["effects"] = test
            elif sequence in ("FEAT_CMPBR","FEAT_CPA"):
                # The independent integer test owns effect evidence.
                pass
            elif sequence:
                stages["negative"] = "native_arm64_test"
                stages["effects"] = test
            elif callback:
                for stage in ("negative", "effects"):
                    stages[stage] = "native_arm64_test"
            elif not state_only and case.get("scope") not in FAULT_SCOPES:
                stages.setdefault("execution", test)
            for stage in ("decode", "lift", "output"):
                stages.setdefault(stage, test)
            if case["disabled"]:
                require(case["disabled"].startswith("requires_"), case)
                stages.setdefault("feature_gate", test)
    if integer_lines is not None:
        check_integer_effects(rows, evidence, lookup, integer_lines)
    if scalar_words is not None:
        check_scalar_access(rows, evidence, lookup, scalar_words)
    if boundary_lines is not None:
        check_recovery_boundaries(rows, evidence, lookup, boundary_lines)
    return evidence, unmatched


def check_scalable_probes(name, probes, words, test, scope, *, other_cpus=None,
                          samples=None, oracle_limits=None):
    lengths = {"max": list(range(128, 2049, 128)), **(other_cpus or {})}
    sample_axis, sample_count = samples or ("", 1)
    sites = Counter()
    for p in probes:
        runtime = p["runtime"]
        cpus = runtime["cpus"]
        require(len(cpus)==1 and cpus[0] in lengths, (name,p))
        cpu = cpus[0]
        limited = runtime.get("oracle_limited_vector_bits", [])
        require(limited == sorted(set(limited)) and set(limited) <= (oracle_limits or {}).get(cpu, set()),
                (name,p,"unrecognized oracle limitation"))
        observed_lengths = [bits for bits in lengths[cpu] if bits not in limited]
        require(observed_lengths, (name,p,"no independent opcode evidence"))
        require(p["test"]==test and p["scope"]==scope and runtime["environment"]=="linux-user"
                and p["oracle"]=="qemu" and p["disabled"]=="requires_sve"
                and (not sample_axis or runtime.get(sample_axis)==sample_count)
                and p["executions"]==len(observed_lengths)*sample_count
                and runtime["vector_bits"]==observed_lengths, (name,p))
        sites[p["byte_order"],p["word"],cpu] += 1
    require(sites == Counter((order,word,cpu) for order in ("le","be")
                             for word in words for cpu in lengths), name)


def check_scalable_lengths(rows):
    for name, base in SVE_LENGTH_FORMS.items():
        if name in SVE_ADDRESS_FORMS:
            wanted = {base | (rn << 16) | (imm << 5) for rn in (0, 1, 31) for imm in range(64)}
        elif name == "rdvl_r_i_":
            wanted = {base | (imm << 5) for imm in range(64)} | {base | 31}
        else:
            wanted = {base | (mul << 16) | (pattern << 5)
                      for mul in range(16) for pattern in range(32)}
            if name in ("cntb_r_s_", "incb_r_rs_", "decd_r_rs_"):
                wanted.add(base | (31 << 5) | 31)  # XZR still reads execution state.
        check_scalable_probes(name, rows[name].get("probes", []), wanted,
                              "native_sve_length_test", "scalable_length_query")


def check_scalable_predicates(rows):
    for name, base in SVE_PREDICATE_FORMS.items():
        words = {base | pd for pd in range(16)}
        if name != "pfalse_p_":
            words = {word | (size << 22) | (pattern << 5)
                     for word in words for size in range(4) for pattern in range(32)}
        check_scalable_probes(name, rows[name].get("probes", []), words,
                              "native_sve_predicate_test", scalable_predicate_scope(name),
                              other_cpus=SVE_PREDICATE_CPUS)


def scalable_predicate_read_words(name, destinations):
    base, _ = SVE_PREDICATE_READ_FORMS[name]
    words = {base | (pg << 10) | (pn << 5) for pg in range(16) for pn in range(16)}
    if name == "cntp_r_p_p_":
        words = {word | (size << 22) | rd for word in words
                 for size in range(4) for rd in destinations}
    return words


def check_scalable_predicate_reads(rows):
    for name, (_, scope) in SVE_PREDICATE_READ_FORMS.items():
        words = scalable_predicate_read_words(name, (0, 17, 31))
        check_scalable_probes(name, rows[name].get("probes", []), words,
                              "native_sve_predicate_reads_test", scope,
                              other_cpus=SVE_PREDICATE_CPUS, samples=("predicate_pairs", 7))


def check_predicate_register_shapes(name, base, mask, words, fields, partitions):
    shapes = defaultdict(list)
    for word in words:
        require(word & mask == base, (name,word))
        regs = tuple((word >> shift) & 15 for shift in fields)
        shapes[tuple(regs.index(reg) for reg in regs)].append(regs)
    # Realize every register in every role of each equality partition,
    # without claiming all physical assignments actually ran.
    require(len(shapes)==partitions, (name,"incomplete register alias partitions"))
    for shape, assignments in shapes.items():
        require(len(assignments)==16 and all(len(set(role))==16 for role in zip(*assignments)),
                (name,shape,"missing physical register"))


def check_predicate_logic_shapes(name, base, words):
    check_predicate_register_shapes(name, base, 0xfff0c210, words, (10,5,16,0), 15)


def check_predicate_permute_shapes(name, base, words):
    for size in range(4):
        group = {word for word in words if (word >> 22) & 3 == size}
        check_predicate_register_shapes((name,size), base, 0xff30fe10, group, (5,16,0), 5)


def scalable_predicate_permute_words(base):
    return {base | (size << 22) | (pm << 16) | (pn << 5) | pd
            for size in range(4) for pm in range(16) for pn in range(16) for pd in range(16)}


def check_scalable_predicate_permute(rows):
    for name, base in SVE_PREDICATE_PERMUTE_FORMS.items():
        probes = rows[name].get("probes", [])
        words = {p["word"] for p in probes}
        check_predicate_permute_shapes(name, base, words)
        check_scalable_probes(name, probes, words, "native_sve_predicate_permute_test",
                              "scalable_predicate_permute", other_cpus=SVE_PREDICATE_CPUS,
                              samples=("predicate_inputs", 5),
                              oracle_limits=SVE_UZP_ORACLE_LIMITS if name.startswith("uzp") else None)


def check_scalable_predicate_logic(rows):
    for name, (base, scope) in SVE_PREDICATE_LOGIC_FORMS.items():
        probes = rows[name].get("probes", [])
        words = {p["word"] for p in probes}
        check_predicate_logic_shapes(name, base, words)
        check_scalable_probes(name, probes, words, "native_sve_predicate_logic_test", scope,
                              other_cpus=SVE_PREDICATE_CPUS, samples=("predicate_inputs", 5))


def check_scalable_predicate_memory(rows):
    for name, base in SVE_PREDICATE_MEMORY_FORMS.items():
        words = {base | ((imm & 0x1f8) << 13) | ((imm & 7) << 10) | (rn << 5) | pt
                 for rn in (0,8,17) for pt in range(16)
                 for imm in (range(512) if rn==pt==0 else (0,1,255,256,511))}
        check_scalable_probes(name, rows[name].get("probes", []), words,
                              "native_sve_predicate_memory_test", "scalable_predicate_memory",
                              other_cpus=SVE_PREDICATE_CPUS)


def check_vector_transfers(rows):
    # Validate the generator against the specification, then demand both
    # execution modes even on the first run without a baseline report.
    expected = {key for key, row in rows.items()
                if row["group"] == "fpsimd" and row["features"] == "FEAT_FP"}
    covered = set(vector_transfers())
    require(covered == expected, ("vector transfer inventory", sorted(covered ^ expected)))
    for key in sorted(expected):
        probes = paired_register_probes(key, rows[key].get("probes", []), "structure_guest")
        require(all(p["disabled"] is None for p in probes), ("unexpected transfer gate", key))
        check_transfer_offsets(key, [p["word"] for p in probes])


def check_transfer_offsets(key, words):
    if key.endswith("_regoff"):
        # Rm, extension and scale distinguish the signed W and X index sites.
        modes = Counter(((w >> 16) & 31, (w >> 13) & 7, (w >> 12) & 1) for w in words)
        if not key.startswith(("LDR_B_", "STR_B_")):
            require(modes[4,3,0] and modes[5,3,1], ("missing shifted index", key))
        if "_BL_" not in key:
            require(modes[4,6,0] and modes[4,6,1] and modes[5,7,1] >= 2,
                    ("missing signed index sites", key))
        return
    if key.endswith("_pos"):
        offsets = {(w >> 10) & 4095 for w in words}
        require(0 in offsets and max(offsets) > 0, ("unsigned offsets", key))
        return
    shift, bits = (5,19) if key.endswith("_loadlit") else (15,7) if "pair_" in key else (12,9)
    sign = 1 << (bits - 1)
    offsets = {(((w >> shift) & (2 * sign - 1)) ^ sign) - sign for w in words}
    require(any(x < 0 for x in offsets) and any(x >= 0 for x in offsets),
            ("signed offsets", key, offsets))


def check_mixed_conversions(rows):
    expected = {k for k, row in rows.items() if row["features"] == "FEAT_FPRCVT"}
    require(len(expected) == 48, ("mixed conversion inventory", len(expected)))
    availability = {}
    for name in sorted(expected):
        references, guests = {}, {}
        for p in rows[name].get("probes", []):
            order = p["byte_order"]
            site = (order,p["word"],p["probe"])
            require(order in ("le","be") and p["disabled"]=="requires_fprcvt"
                    and p["test"]=="native_floating_execution_test", (name,p))
            if p["oracle"]=="qemu_sequence":
                available = p.get("native_available")
                require(type(available) is bool and availability.setdefault(order,available)==available
                        and p.get("scope")=="equivalent_sequence" and "runtime" not in p
                        and site not in references and p["executions"]>0 and p["executions"]%2==0,
                        ("mixed reference",name,p))
                # Each reference result checks both host merge modes.
                references[site] = p["executions"]//2
            else:
                check_guest_profile(name,p,["max"],["v31","nzcv","fpcr","fpsr"])
                require(p.get("scope")=="mixed_conversion_guest" and site not in guests,
                        ("mixed execution",name,p))
                guests[site] = p["executions"]
        little = {(word,probe):n for (order,word,probe),n in references.items() if order=="le"}
        require(len(little)==2 and {w & 1023 for w,_ in little}=={31,1023}
                and references=={(order,w,p):n for (w,p),n in little.items() for order in ("le","be")},
                ("mixed conversion alias or order",name))
        require(guests=={site:n for site,n in references.items() if availability[site[0]]},
                ("mixed conversion execution",name))


def paired_register_probes(name, probes, scope):
    fields,tests = {
        "structure_guest": (["v31","v0","v1","v2","memory64","x3_offset","x0"],
                            ("native_structure_execution_test","native_structure_big_endian_test")),
        "bfloat_guest": (["destination","fpsr"],("native_vector_execution_test",)*2),
        "floating_guest": (["v0","nzcv","fpsr"],("native_floating_execution_test",)*2),
    }[scope]
    sites = {"le":{}, "be":{}}
    for p in probes:
        check_guest_profile(name,p,["max"],fields)
        order = sites[p["byte_order"]]
        require(p["test"]==tests[p["byte_order"]=="be"] and p.get("scope")==scope and p["probe"] not in order
                and p["executions"]>0, ("register site",name,p))
        order[p["probe"]] = (p["word"],p["executions"],p["disabled"],p.get("transfer"))
    require(sites["le"] and sites["le"]==sites["be"], ("register data orders",name))
    return [p for p in probes if p["byte_order"]=="le"]


def check_floating_orders(rows):
    for name,row in rows.items():
        if row["group"]!="float" or row["features"] in ("FEAT_BF16","FEAT_FPRCVT"):
            continue
        scope = "structure_guest" if row["mnemonic"]=="FMOV" else "floating_guest"
        paired_register_probes(name,row.get("probes",[]),scope)


def check_bfloat(rows):
    forms = {"BFCVT_BS_floatdp1": (0x1e634020,),
             "BFCVTN_asimdmisc_4S": (0x0ea16820, 0x4ea16820)}
    forms["BFMLAL_asimdsame2_F_"] = (0x2ec2fc20, 0x6ec2fc20)
    forms["BFMLAL_asimdelem_F"] = tuple(
        base | high | low for base in (0x0fc2f020, 0x4fc2f020)
        for high in (0, 0x800) for low in (0, 0x100000, 0x200000, 0x300000))
    forms["BFDOT_asimdsame2_D"] = (0x2e42fc20, 0x6e42fc20)
    forms["BFDOT_asimdelem_E"] = tuple(
        base | high | low for base in (0x0f42f020, 0x4f42f020)
        for high in (0, 0x800) for low in (0, 0x200000))
    forms["BFMMLA_asimdsame2_E"] = (0x6e42ec20,)
    expected = {name for name, row in rows.items() if row["features"] == "FEAT_BF16"}
    require(expected == set(forms), ("BF16 inventory", expected))
    for name, bases in forms.items():
        destinations = (0, 1) if name.startswith("BFCVT") else (0, 1, 2)
        required = {base | dst for base in bases for dst in destinations}
        for probe in paired_register_probes(name,rows[name].get("probes", []),"bfloat_guest"):
            word = probe["word"]
            require(word in required and probe["oracle"] == "qemu" and
                    probe["disabled"] == "requires_bf16" and probe["executions"] == 8192,
                    ("BF16 operands, gate or samples", name, probe))
            required.remove(word)
        require(not required, ("BF16 missing cases", name, required))


def check_half_matrix(rows):
    for suffix, feature, base in (("FP16", "f16mm", 0x4ec2ec20),
                                  ("FP32", "f16f32mm", 0x4e42ec20)):
        name = "FMMLA_asimd_FP16" + suffix
        require({k for k, row in rows.items() if row["features"] == "FEAT_" + feature.upper()}
                == {name}, ("FMMLA inventory", feature))
        words = {base | dst for dst in range(3)}
        for probe in rows[name].get("probes", []):
            if probe["oracle"] != "qemu_sequence":
                continue
            require(probe["word"] in words and probe["disabled"] == "requires_" + feature
                    and probe["executions"] == 256, ("FMMLA operands, gate or samples", probe))
            words.remove(probe["word"])
        require(not words, ("FMMLA missing cases", name, words))


def check_half_dot(rows):
    names = {"FDOT_asimdelem_FP16FP32": True, "FDOT_asimdsame2_FP16FP32": False}
    require({name for name, row in rows.items() if row["features"] == "FEAT_F16F32DOT"}
            == names.keys(), "FDOT inventory")
    for name, indexed in names.items():
        required = {(q, lane, dst) for q in range(2) for lane in range(4 if indexed else 1)
                    for dst in range(3)}
        for probe in rows[name].get("probes", []):
            if probe["oracle"] != "qemu_sequence":
                continue
            word = probe["word"]
            lane = ((word >> 10 & 2) | (word >> 21 & 1)) if indexed else 0
            key = (word >> 30 & 1, lane, word & 31)
            require(key in required and (word >> 5 & 31, word >> 16 & 31) == (1, 2)
                    and probe["disabled"] == "requires_f16f32dot" and probe["executions"] == 256,
                    ("FDOT operands, gate or samples", name, probe))
            required.remove(key)
        require(not required, ("FDOT missing cases", name, required))


def check_float8_products(rows):
    inventory = {k:r for k,r in rows.items()
                 if r["group"]=="advsimd" and r["features"] in FLOAT8_PRODUCTS}
    require(Counter(r["features"] for r in inventory.values()) ==
            Counter({feature:12 if feature=="FEAT_FP8FMA" else
                     2 if "DOT" in feature else 1 for feature in FLOAT8_PRODUCTS}),
            "FP8 product inventory")
    seen = set()
    for name,row in inventory.items():
        feature = row["features"]
        dot = "DOT" in feature
        indexed = "_asimdelem_" in name
        lengths = (0,1) if dot else (None,)
        count = (8 if feature=="FEAT_FP8DOT2" else 4 if dot else 16) if indexed else 1
        required = {(q,i,d) for q in lengths for i in range(count)
                    for d in ((0,) if i else (0,1,2))}
        for p in row.get("probes",[]):
            w = p["word"]
            # Decode H:L:M:Rm[3] independently of the test generator.
            index = ((w>>11 & 1)*8 + (w>>21 & 1)*4 + (w>>20 & 1)*2 + (w>>19 & 1))
            lane = index*count//16 if indexed else 0
            right = (w>>16)&((128//count-1) if indexed else 31)
            key = (w>>30 & 1 if dot else None,lane,w & 31)
            require(key in required and w not in seen and (w>>5 & 31)==1
                    and right==(128//count-1 if indexed and lane==count-1 else 2)
                    and p["test"]=="native_vector_execution_test" and p["executions"]==64
                    and p["oracle"]=="numeric_model" and p["disabled"]=="requires_"+feature[5:].lower(),
                    ("FP8 product operand or evidence",name,p))
            required.remove(key)
            seen.add(w)
        require(not required, ("missing FP8 product operands",name,required))


def check_float8(rows):
    expected = {name for name,row in rows.items()
                if row["features"] == "FEAT_FP8" and row["group"] == "advsimd"}
    bases = {"F1CVTL_asimdmisc_V":(0x2e217820,), "F2CVTL_asimdmisc_V":(0x2e617820,),
             "BF1CVTL_asimdmisc_V":(0x2ea17820,), "BF2CVTL_asimdmisc_V":(0x2ee17820,),
             "FCVTN_asimdsame2_D":(0x0e42f420,), "FCVTN_asimdsame2_H":(0x0e02f420,),
             "FSCALE_asimdsamefp16_only":(0x2ec23c20,),
             "FSCALE_asimdsame_only":(0x2ea2fc20,0x2ee2fc20)}
    require(expected == set(bases), ("FP8 inventory",expected))
    for name,forms in bases.items():
        required = {base | q<<30 | d for base in forms for q in (0,1)
                    if q or base!=0x2ee2fc20 for d in range(2 if "CVTL" in name else 3)}
        for p in rows[name].get("probes",[]):
            require(p["word"] in required and p["test"] == "native_vector_execution_test"
                    and p["disabled"] == "requires_fp8" and p["oracle"] == "numeric_model"
                    and p["executions"] == 256, ("FP8 operand or evidence",name,p))
            required.remove(p["word"])
        require(not required, ("missing FP8 operands",name,required))


def check_absolute_extrema(rows):
    expected = {name for name, row in rows.items()
                if row["features"] == REFERENCE_SEQUENCES["absolute.o.le"]}
    require(expected == {op + suffix for op in ("FAMAX", "FAMIN")
                         for suffix in ("_asimdsame_only", "_asimdsamefp16_only")},
            ("FAMINMAX inventory", expected))
    for name in sorted(expected):
        # Cover both vector lengths, all three precisions and both aliases.
        shapes = {(0, 3), (1, 3)} if "fp16" in name else {(0, 2), (1, 2), (1, 3)}
        required = {(q, size, dst) for q, size in shapes for dst in (0, 1, 2)}
        for probe in rows[name].get("probes", []):
            if probe["oracle"] != "qemu_sequence":
                continue
            word = probe["word"]
            key = (word >> 30 & 1, word >> 22 & 3, word & 31)
            require(key in required and (word >> 5 & 31, word >> 16 & 31) == (1, 2)
                    and probe["disabled"] == "requires_faminmax" and probe["executions"] == 512,
                    ("FAMINMAX operands, gate or samples", name, probe))
            required.remove(key)
        require(not required, ("FAMINMAX missing cases", name, required))


def check_packed_lookup(rows):
    parts = {"LUTI2_asimdtbl_L5": 4, "LUTI2_asimdtbl_L6": 8,
             "LUTI4_asimdtbl_L5": 2, "LUTI4_asimdtbl_L7": 4}
    expected = {key for key, row in rows.items()
                if row["features"] == "FEAT_AdvSIMD && FEAT_LUT"}
    require(expected == set(parts), ("LUT inventory", expected))
    for name, count in parts.items():
        seen = set()
        for p in rows[name].get("probes", []):
            if p["oracle"] != "qemu_sequence":
                continue
            require(p["disabled"] == "requires_lut" and p["executions"] == 80,
                    ("LUT gate or sample count", name))
            word = p["word"]
            part = ((word >> 12) & 7) * count // 8
            key = (part, word & 31, (word >> 5) & 31, (word >> 16) & 31)
            require(key not in seen, ("duplicate LUT probe", name, key))
            seen.add(key)
        require(seen == {(part, *regs) for part in range(count)
                         for regs in ((0,1,2), (1,1,2), (2,1,2), (0,31,31))},
                ("LUT register and part coverage", name))


def check_floating_atomics(rows):
    expected = {k for k, row in rows.items() if row["features"] == "FEAT_LSFE"}
    require(len(expected) == 120, ("LSFE inventory", len(expected)))
    for name in sorted(expected):
        modes = defaultdict(list)
        for probe in rows[name].get("probes", []):
            if probe["oracle"] == "callback":
                require(probe["disabled"] == "requires_lsfe" and probe["executions"] == 4625,
                        ("LSFE gate and fault checks", name))
                modes[probe["byte_order"]].append(probe["word"])
        dest = 31 if rows[name]["mnemonic"].startswith("ST") else 0
        require(len(modes["le"]) == 2 and sorted(modes["le"]) == sorted(modes["be"]) and
                {(word >> 16 & 31, word & 31) for word in modes["le"]} == {(1, dest), (31, 31)},
                ("LSFE register and byte order coverage", name, modes))


def paired_pointer_probes(row, scope, executions):
    """Match every isolated host check with the same executed encoding and site."""
    probes = row.get("probes",[])
    callbacks = [p for p in probes if p["oracle"] == "callback"]
    def identity(p):
        return p["test"],p["probe"],p["word"],p["byte_order"]
    pending = {identity(p) for p in callbacks}
    require(len(pending) == len(callbacks), ("duplicate callback",scope))
    for p in probes:
        if p["oracle"] == "callback":
            continue
        require(p["oracle"] == "qemu" and p.get("scope") == scope and p["disabled"] is None
                and p["executions"] == executions and identity(p) in pending,
                ("unmatched execution",scope,p))
        if scope == "load_guest":
            check_guest_profile(scope,p,["max"],["x0","x1","sp"])
        else:
            check_guest_profile(scope,p,["max"],["x0","x7","x9","x16","x17","x29","x30","sp",
                                                 "destination","link"])
        if scope == "branch_guest":
            require(p.get("images") == ["fixed","rebased"],p)
        pending.remove(identity(p))
    require(not pending, ("missing execution",scope,pending))
    modes = defaultdict(set)
    for p in callbacks:
        modes[p["byte_order"]].add((p["probe"],p["word"]))
    require(set(modes)=={"le","be"} and modes["le"]==modes["be"], ("unpaired sites",scope))
    return callbacks


def check_authenticated_branches(rows):
    for link,stem in enumerate(("BRA","BLRA")):
        for b,key in enumerate("AB"):
            base = 0xd61f0800 | link<<21 | b<<10
            for zero in (False,True):
                name = stem+key+("Z_64_branch_reg" if zero else "_64P_branch_reg")
                require(name in rows and rows[name]["features"]=="FEAT_PAuth",name)
                expected = ({base | 9<<5 | 31} if zero else
                            {base | 1<<24 | n<<5 | m for n,m in ((16,7),(17,31))})
                probes = paired_pointer_probes(rows[name],"branch_guest",16)
                require(len(probes)==2*len(expected) and {p["word"] for p in probes}==expected,name)
                for p in probes:
                    require(p["test"]=="native_call_execution_test" and p["oracle"]=="callback"
                            and p["executions"]==6 and p["disabled"]=="requires_pauth"
                            and p.get("images")==["fixed","rebased"],(name,p))


def check_synchronous_traps(rows):
    for name, signal, sites in (
            ("UDF_only_perm_undef","SIGILL",{"stop+0":0,"choose+4":0xffff}),
            ("BRK_EX_exception","SIGTRAP",{"breakpoint_stop+0":0xd4224680,
                                          "breakpoint_choose+4":0xd43fffe0})):
        require(name in rows,name)
        modes = {"le":{}, "be":{}}
        for p in rows[name].get("probes",[]):
            check_guest_profile(name,p,["cortex-a53","max"],["fault_pc","signal"])
            observed = modes[p["byte_order"]]
            require(p["test"]=="native_call_traps_test" and p["executions"]==1
                    and p["disabled"] is None and p.get("scope")=="synchronous_trap"
                    and p.get("signal")==signal and p["probe"] not in observed,(name,p))
            observed[p["probe"]] = p["word"]
        require(modes["le"]==modes["be"]==sites, ("trap sites",name,modes))


def check_prefetch(rows):
    for name, count in (("PRFM_P_ldst_pos",32), ("PRFM_P_ldst_regoff",24),
                        ("PRFM_P_loadlit",32), ("PRFUM_P_ldst_unscaled",32),
                        ("RPRFM_R_ldst_regoff",64)):
        require(name in rows, name)
        observed = {}
        for p in rows[name].get("probes", []):
            require(p["test"]=="native_prefetch_execution_test" and p["disabled"] is None,
                    ("prefetch evidence",name,p))
            if p["oracle"]=="qemu":
                check_guest_profile(name,p,["cortex-a53","max"],["x1","x2","sp","nzcv"])
                require(p.get("scope")=="preserved_hint_state" and p["executions"]==16
                        and p["runtime"].get("nzcv_inputs")==16,(name,p))
            else:
                require(p["oracle"]=="integer_model" and p["executions"]==32
                        and p.get("scope")=="prefetch_request" and "runtime" not in p,(name,p))
            word = p["word"]
            code = word & 31
            if count == 64:
                code = ((word>>15 & 1)<<5) | ((word>>12 & 3)<<3) | (word&7)
            key = p["oracle"], p["byte_order"], code
            require(key not in observed, ("duplicate prefetch", name, key))
            observed[key] = word, p["probe"]
        require(len(observed)==4*count, ("prefetch operation inventory",name))
        for i in range(count):
            sites = {observed.get((oracle,order,i)) for oracle in ("integer_model","qemu")
                     for order in ("le","be")}
            require(None not in sites and len(sites)==1, ("prefetch operation pairing",name,i))


SYSTEM_CONTROLS = {
    "ERET_64E_branch_reg": (0xd69f03e0, None),
    "DRPS_64E_branch_reg": (0xd6bf03e0, None),
    "WFE_HI_hints": (0xd503205f, None),
    "WFI_HI_hints": (0xd503207f, None),
    "WFET_only_systeminstrswithreg": (0xd5031000, "wfxt"),
    "WFIT_only_systeminstrswithreg": (0xd5031020, "wfxt"),
    "BTI_HB_hints": (0xd503241f, "bti"),
    "DSB_BOn_barriers": (0xd503323f, "xs"),
    "SHUH_HI_hints": (0xd503265f, "cmh"),
    "STSHH_HI_hints": (0xd503261f, "pcdphint"),
    "STCPH_HI_hints": (0xd503269f, "cmh"),
    "CLRBHB_HI_hints": (0xd50322df, "clrbhb"),
    "ESB_HI_hints": (0xd503221f, "ras"),
    "PSB_HC_hints": (0xd503223f, "spe"),
    "TSB_HC_hints": (0xd503225f, "trf"),
    "GCSB_HD_hints": (0xd503227f, "gcs"),
}


PSTATE_WORD_GATES = {
    base | (imm << 8): gate
    for base, gate in {0xd500407f:"uao", 0xd500409f:"pan", 0xd503403f:"ssbs",
                       0xd503405f:"dit", 0xd503409f:"mte", 0xd50340df:None, 0xd50340ff:None}.items()
    for imm in (0, 1, 14, 15)
}
PSTATE_WORD_GATES.update({0xd501401f | (i << 8): "nmi" if i < 2 else "ebep" for i in range(4)})


def check_system_access(rows):
    forms = {
        "MRRS_RS_systemmovepr": (0xd5700000,"sysreg128",(0,2)),
        "MSRR_SR_systemmovepr": (0xd5500000,"sysreg128",(0,2,30)),
        "SYS_CR_systeminstrs": (0xd5080000,None,(0,1,31)),
        "SYSL_RC_systeminstrs": (0xd5280000,None,(0,1,31)),
        "SYSP_CR_syspairinstrs": (0xd5480000,"sysinstr128",(0,2,30,31)),
    }
    expected = {}
    for key,(base,gate,regs) in forms.items():
        selectors = (0,0x24680,0xfffe0 if gate=="sysreg128" else 0x7ffe0)
        expected[key] = {base|selector|rt: gate for selector in selectors for rt in regs}
    expected["MSR_SI_pstate"] = PSTATE_WORD_GATES
    for name,words in expected.items():
        require(name in rows and rows[name]["group"]=="system",name)
        probes = rows[name].get("probes",[])
        require(len(probes)==len(words) and {p["word"] for p in probes}==set(words),name)
        for p in probes:
            gate = words[p["word"]]
            require(p["test"]=="native_call_execution_test" and p["oracle"]=="callback"
                    and p["scope"]=="system_access" and p["executions"]==2 and p["byte_order"]=="le"
                    and p["disabled"]==("requires_"+gate if gate else None), (name,p))


def check_environment(rows):
    for name,base in (("SVC_EX",0xd4000001),("HVC_EX",0xd4000002),("SMC_EX",0xd4000003),
                      ("HLT_EX",0xd4400000),("DCPS1_DC",0xd4a00001),("DCPS2_DC",0xd4a00002),
                      ("DCPS3_DC",0xd4a00003),("CHKFEAT_HF",0xd503251f),("HINT_HM",0xd503201f)):
        hint = name in ("CHKFEAT_HF","HINT_HM")
        key = name+("_hints" if hint else "_exception")
        require(key in rows and rows[key]["group"]=="system",key)
        probes = rows[key].get("probes",[])
        if name=="CHKFEAT_HF":
            expected = {base}
        elif hint:
            allocated = {*range(9),10,12,14,*range(16,21),22,*range(24,33),34,36,38,39,40,
                         *range(48,53)}
            expected = {base | i<<5 for i in range(128) if i not in allocated}
        else:
            expected = {base | i<<5 for i in (0,1,32768,65535)}
        require(len(probes)==len(expected) and {p["word"] for p in probes}==expected,key)
        for p in probes:
            require(p["test"]=="native_call_execution_test" and p["byte_order"]=="le"
                    and p["executions"]==(32 if hint else 2)
                    and p["oracle"]==("integer_model" if hint else "callback")
                    and p["scope"]==("hint_registers" if hint else "environment_callback")
                    and p["disabled"]==("requires_chk" if name=="CHKFEAT_HF" else None),
                    (key,p))


def check_pointer_hints(rows):
    # Independent HINT indices. PACIAZ also signs the input to XPACLRI.
    for index,name,count in ((7,"XPACLRI",2),(8,"PACIA1716",4),(10,"PACIB1716",4),
                             (12,"AUTIA1716",4),(14,"AUTIB1716",4),(24,"PACIAZ",10),
                             (26,"PACIBZ",6),(28,"AUTIAZ",4),(30,"AUTIBZ",4),(39,"PACM",32)):
        key = name+"_HI_hints"
        probes = rows.get(key,{}).get("probes",[])
        gate = "requires_pauth_lr" if name=="PACM" else "requires_pauth"
        expected = Counter({("callback","pointer_hint_callback",gate,count):1})
        if name!="PACM":
            expected["qemu","pointer_hint_guest",None,32] = 2 if name=="PACIAZ" else 1
        require(Counter((p["oracle"],p["scope"],p["disabled"],p["executions"])
                        for p in probes)==expected,key)
        for p in probes:
            require(p["word"]==0xd503201f | (index<<5) and p["byte_order"]=="le" and
                    p["test"]=="native_call_execution_test",(key,p))


def check_return_faults(name,probes,word,site,gate):
    faults = [p for p in probes if p["oracle"]=="qemu"]
    require(Counter(p["byte_order"] for p in faults)=={"le":1,"be":1},("return fault orders",name))
    for p in faults:
        check_guest_profile(name,p,["cortex-a53","max"],["bypass_exit","fault_pc","signal","si_code","si_addr"])
        require(p["test"]=="native_call_execution_test" and p["executions"]==1
                and p["word"]==word and p["probe"]==site and p["disabled"]==gate
                and p.get("scope")=="exception_return_fault" and p.get("bypass_exit")==42
                and (p.get("signal"),p.get("code"))==FAULT_SCOPES["exception_return_fault"],
                ("return fault",name,p))
    return [p for p in probes if p["oracle"]!="qemu"]


def check_system_controls(rows):
    for name,(base,gate) in SYSTEM_CONTROLS.items():
        require(name in rows and rows[name]["group"]=="system", name)
        options = (0,)
        if gate=="wfxt":
            options = (0,1,31)
        elif gate in ("xs","bti"):
            options = tuple(i << (10 if gate=="xs" else 6) for i in range(4))
        elif name.startswith(("SHUH_","STSHH_")):
            options = (0,32)
        expected = Counter((base|i,"callback") for i in options)
        if name=="ERET_64E_branch_reg":
            expected[base,"integer_model"] += 1
        probes = rows[name].get("probes",[])
        if name in ("ERET_64E_branch_reg","DRPS_64E_branch_reg"):
            site = "control0+4" if name=="ERET_64E_branch_reg" else "control1+4"
            probes = check_return_faults(name,probes,base,site,None)
        require(Counter((p["word"],p["oracle"]) for p in probes)==expected, name)
        for p in probes:
            model = p["oracle"]=="integer_model"
            require(p["disabled"]==("requires_"+gate if gate else None)
                    and p["scope"]==("exception_return_routing" if model else "host_callback")
                    and p["executions"]==(2048 if model else 2) and p["byte_order"]=="le"
                    and p["test"]=="native_call_execution_test", (name,p))


def check_exception_returns(rows):
    for i,key in enumerate("AB"):
        name = "ERETA"+key+"_64E_branch_reg"
        require(name in rows and rows[name]["features"] == "FEAT_PAuth", name)
        word = 0xd69f0bff | i << 10
        site = "transfer"+key.lower()+"+4"
        probes = check_return_faults(name,rows[name].get("probes",[]),word,site,"requires_pauth")
        expected = {(order,kind) for order in ("le","be") for kind in ("callback","integer_model")}
        require(len(probes)==4 and {(p["byte_order"],p["oracle"]) for p in probes}==expected,name)
        for p in probes:
            model = p["oracle"]=="integer_model"
            require(p["word"]==word and p["probe"]==site and "runtime" not in p
                    and p["scope"]==("exception_return_routing" if model else "host_callback")
                    and p["test"]=="native_call_execution_test" and p["executions"]==(4096 if model else 2)
                    and p["disabled"]=="requires_pauth", ("exception return", name, p))


def dual_callbacks(name, row):
    probes = row.get("probes", [])
    callbacks = [p for p in probes if p["oracle"] == "callback"]
    count = 320 if "171615" in name or name.startswith("PAC") else 256
    models = []
    for p in probes:
        if p["oracle"] == "callback":
            continue
        require(isinstance(p.get("native_available"),bool) and "runtime" not in p
                and p["oracle"]=="integer_model" and p.get("scope")=="dual_modifier_control"
                and p["executions"]==count and p["test"]=="native_call_execution_test"
                and p["disabled"]=="requires_pauth_lr", ("dual modifier evidence", name, p))
        models.append(p)

    def identities(items):
        return Counter((p["word"],p["probe"],p["byte_order"]) for p in items)

    sites = {(p["word"],p["probe"]) for p in callbacks}
    expected = Counter((w,site,order) for w,site in sites for order in ("le","be"))
    require(sites and identities(callbacks)==identities(models)==expected, ("dual modifier pairing", name))
    require(all("runtime" not in p for p in callbacks), ("callback guest credit",name))
    return callbacks


def check_register_link_sites(rows):
    for key in "AB":
        for name, shift in (("AUTI"+key+"SPPCR_64LRR_dp_1src",5),
                            ("RETA"+key+"SPPCR_64M_branch_reg",0)):
            require(name in rows and rows[name]["features"] == "FEAT_PAuth_LR", name)
            probes = dual_callbacks(name, rows[name])
            require(len(probes)==4 and {(p["word"] >> shift) & 31 for p in probes} == {7,16},
                    ("link site registers", name))
            for p in probes:
                require(p["test"] == "native_call_execution_test" and p["oracle"] == "callback"
                        and p["executions"] == 6 and p["disabled"] == "requires_pauth_lr",
                        ("link site evidence", name, p))


def check_link_operations(rows):
    for key in "AB":
        for stem, count in (("PACI"+key+"SP_HI_hints",2), ("AUTI"+key+"SP_HI_hints",1),
                            ("RETA"+key+"_64E_branch_reg",1),
                            ("PACI"+key+"SPPC_64LR_dp_1src",2),
                            ("PACNBI"+key+"SPPC_64LR_dp_1src",2),
                            ("AUTI"+key+"SPPC_only_dp_1src_imm",2),
                            ("RETA"+key+"SPPC_only_miscbranch",2)):
            extended = "SPPC" in stem
            expected = "FEAT_PAuth_LR" if extended else "FEAT_PAuth"
            gate = "requires_pauth_lr" if extended else "requires_pauth"
            require(stem in rows and rows[stem]["features"] == expected, ("link inventory", stem))
            probes = (dual_callbacks(stem, rows[stem]) if extended else
                      paired_pointer_probes(rows[stem],"return_guest",8))
            require(len(probes) == 2*count
                    and len({p["probe"] for p in probes}) == count,
                    ("link sequence coverage", stem))
            for p in probes:
                require(p["test"] == "native_call_execution_test" and p["oracle"] == "callback"
                        and p["executions"] == 6 and p["disabled"] == gate, ("link evidence", stem, p))


def check_authenticated_loads(rows):
    expected = {k for k in rows if k.endswith("_ldst_pac")}
    require(len(expected) == 4, ("authenticated load inventory", expected))
    for name in expected:
        row = rows[name]
        require(row["features"] == "FEAT_PAuth", name)
        writeback = "_64W_" in name
        fields = {(0,1,d) for d in (512,1023,0,1,511)} | {(31,1,1)}
        if not writeback:
            fields.update(((1,1,1023),(0,31,1)))
        modes = defaultdict(set)
        for p in paired_pointer_probes(row,"load_guest",4):
            word = p["word"]
            require(p["test"] == "native_memory_execution_test" and p["oracle"] == "callback"
                    and p["disabled"] == "requires_pauth" and p["executions"] == 2
                    and bool(word & 0x800) == writeback, ("authenticated load probe", name, p))
            imm = ((word >> 13) & 512) | ((word >> 12) & 511)
            modes[p["byte_order"]].add((word & 31, (word >> 5) & 31, imm))
        require(modes["le"] == fields == modes["be"], ("authenticated load operands", name, modes))


def check_pointer_registers(rows):
    # Select the independent Arm inventory by encoding class. The PC-based
    # and authenticated branch classes have separate control-flow obligations.
    counts = Counter()
    words = set()
    for name, row in rows.items():
        feature = row["features"]
        link = feature == "FEAT_PAuth_LR" and name.endswith("171615_64LR_dp_1src")
        if not link and not (feature == "FEAT_PAuth" and name.endswith(("_dp_1src", "_dp_2src"))):
            continue
        counts[feature] += 1
        probes = dual_callbacks(name, row) if link else row.get("probes", [])
        gate = "requires_pauth_lr" if link else "requires_pauth"
        inputs = set()
        observable = set()
        executed = set()
        callbacks = defaultdict(set)
        for probe in probes:
            word = probe["word"]
            order = probe["byte_order"]
            site = (word,probe["probe"])
            if probe["oracle"] == "qemu":
                check_guest_profile(name,probe,["max"],["x0","x1","x2","sp"])
                require(not link and probe["test"] == "native_call_execution_test"
                        and probe.get("scope") == "same_process_registers"
                        and probe["executions"] == 32 and (order,site) not in executed
                        and probe["disabled"] is None,
                        ("pointer execution",name,probe))
                executed.add((order,site))
                continue
            # Only inputs with a visible result and an independent
            # modifier can be compared for successful authentication.
            if not link and (word & 31) == 0 and not (
                    name.startswith("AUT") and ((word >> 5) & 31) == 0):
                observable.add((order,site))
            require(probe["test"] == "native_call_execution_test" and
                    probe["oracle"] == "callback" and probe["executions"] == 2 and
                    probe["disabled"] == gate and (order,word) not in words, ("pointer probe", name, probe))
            words.add((order,word))
            callbacks[order].add(site)
            inputs.add((word & 31, (word >> 5) & 31, (word >> 16) & 31))
        if link:
            expected = {(30,31,1)}
        elif name.startswith("PACGA_"):
            expected = {(0,1,2),(0,31,31)}
        elif name.startswith("XPAC"):
            expected = {(0,31,1)}
        elif "_64Z_" in name:
            expected = {(0,31,1),(31,31,1)}
        else:
            expected = {(0,1,1),(0,0,1),(0,31,1)}
        require(set(callbacks)=={"le","be"} and callbacks["le"]==callbacks["be"],
                ("unpaired register callbacks",name))
        require(inputs == expected, ("pointer operands", name, inputs))
        require(executed == observable, ("pointer execution words",name,executed,observable))
    require(counts == {"FEAT_PAuth":19, "FEAT_PAuth_LR":4}, ("pointer inventory", counts))


def memory_evidence(name, probes, gate, counts, producer="native_memory_execution_test"):
    modes = {}
    for p in probes:
        key = (p["oracle"], p["byte_order"])
        require(p["test"] == producer and key not in modes
                and p["disabled"] == gate and p["executions"] == counts.get(p["oracle"]),
                ("memory evidence", name, p))
        modes[key] = (p["word"], p["probe"])
    require(set(modes) == {(kind, order) for kind in counts
                           for order in ("le", "be")} and len(set(modes.values())) == 1,
            ("memory differential coverage", name, modes))
    return probes[0]["word"]


def lse_selectors():
    # Ignore only Rs, Rn and Rt. Other extensions
    # have separate evidence. These are the selectors exercised by the LSE loops.
    for mode in range(4):
        ordering = ((mode & 2) << 21) | ((mode & 1) << 15)
        for size in range(4):
            yield 0x08a07c00 | size << 30 | ordering
            for action in range(9):
                yield 0x38200000 | size << 30 | mode << 22 | action << 12
        for wide in range(2):
            yield 0x08207c00 | wide << 30 | ordering


def check_lse(rows, evidence):
    expected = set(lse_selectors())
    seen = set()
    for name,row in rows.items():
        if row["group"]!="general" or row["features"]!="FEAT_LSE":
            continue
        probes = row.get("probes",[])
        selectors = {p["word"] & 0xffe0fc00 for p in probes}
        require(len(selectors)==1 and selectors <= expected and not seen & selectors,name)
        for p in probes:
            require(p["test"]=="native_memory_execution_test" and p["oracle"]=="qemu"
                    and p["disabled"]=="requires_lse" and p["executions"]>0,name)
        seen.update(selectors)
        evidence[name].update(effects="native_arm64_test",negative="native_arm64_test")
    require(seen==expected, ("LSE missing selectors",expected-seen))


def check_checked_atomics(rows):
    counts = Counter()
    seen = set()
    for name, row in rows.items():
        feature = row["features"]
        if feature not in ("FEAT_THE", "FEAT_D128 && FEAT_THE"):
            continue
        counts[feature] += 1
        probes = row.get("probes", [])
        word = check_transfer_evidence(name,probes,"requires_the",16,1040,
                                       "descriptor_reference","descriptor_guest",
                                       ["x0","x1","x2","x3","x4","nzcv","memory16"])
        gate = "requires_d128" if feature=="FEAT_D128 && FEAT_THE" else None
        for p in probes:
            if p["oracle"]=="qemu_sequence":
                require(p.get("nzcv_inputs")==16, ("descriptor reference flags",name,p))
            elif p["oracle"]=="qemu":
                require(p["runtime"].get("nzcv_inputs")==16, ("descriptor guest flags",name,p))
            elif p["oracle"]=="integer_model":
                require("d128_disabled" in p and p["d128_disabled"]==gate
                        and p.get("consumed_flags")==["n","z","c","v"]
                        and p.get("scope")=="descriptor_data_and_flags" and "runtime" not in p,
                        ("checked descriptor evidence",name,p))
        require(word not in seen, ("duplicate checked atomic", name))
        seen.add(word)
    require(counts == {"FEAT_THE":32, "FEAT_D128 && FEAT_THE":32}, ("RCW inventory", counts))


def check_bulk_transfers(rows):
    # Each word needs both its isolated fault callback and its own observed
    # transition in an uninterrupted, linked sequence with three active stages.
    counts = Counter()
    words = set()
    for name, row in rows.items():
        features = row["features"]
        if "FEAT_MOPS" not in features:
            continue
        counts[features] += 1
        probes = [p for p in row.get("probes", []) if p["test"] == "native_bulk_execution_test"]
        by_mode = {(p["byte_order"], p["oracle"]):p for p in probes}
        require(len(probes)==4 and set(by_mode)=={(order, oracle) for order in ("le","be")
                                                  for oracle in ("callback","qemu")},
                ("bulk stage", name, probes))
        word = by_mode["le","callback"]["word"]
        require(word not in words, ("duplicate stage",name))
        # Copy selects the stage in bits 23:22, fill in bits 15:14.
        shift = 14 if (word >> 22) & 3 == 3 else 22
        stage = (word >> shift) & 3
        site = re.fullmatch(r"bulk([0-9]+)",by_mode["le","callback"]["probe"])
        require(site and stage < 3 and int(site[1]) % 3 == stage, ("bulk stage site",name))
        mte_gate = "requires_mte" if "FEAT_MTE" in features else None
        for order in ("le","be"):
            probe,trace = by_mode[order,"callback"],by_mode[order,"qemu"]
            require(probe["disabled"]=="requires_mops" and trace["disabled"] is None
                    and "mte_disabled" in trace and trace["mte_disabled"]==mte_gate
                    and probe["executions"]==trace["executions"]==1
                    and trace.get("scope")=="stage_registers_sequence_memory"
                    and probe["word"]==trace["word"]==word and probe["probe"]==site[0]
                    and trace["probe"]==f"trial{int(site[1])-stage}+{4*stage}",
                    ("bulk stage evidence",name,order))
            check_guest_profile(name, trace, ["max"], ["x0","x1","x2","nzcv","sequence_memory"])
        words.add(word)
    require(counts == {"FEAT_MOPS":108, "FEAT_MOPS && FEAT_MTE":12},
            ("bulk inventory", counts))


def check_ordered_pairs(rows):
    expected = {k for k, row in rows.items() if row["features"] == "FEAT_LSCP"}
    require(expected == {op+"_64_ldiappstilp" for op in ("LDAP","LDAPP","STLP")},
            ("LSCP inventory", expected))
    check_ordered_group(rows, expected, "requires_lscp")


def check_rcpc3(rows):
    expected = {k for k, row in rows.items() if "FEAT_LRCPC3" in row["features"]}
    require(expected == set(rcpc3_transfers()), ("RCpc3 inventory", expected))
    check_ordered_group(rows, expected, "requires_rcpc3")


def check_transfer_evidence(name, probes, gate, count, model_count,
                            reference_scope, guest_scope, observed, producer="native_memory_execution_test"):
    # The runtime capability belongs to this machine word and data order.
    available = {}
    model = [p for p in probes if p["oracle"]!="qemu"]
    word = memory_evidence(name, model, gate, {"callback":2, "integer_model":model_count, "qemu_sequence":count}, producer)
    guests = set()
    for p in probes:
        order = p["byte_order"]
        if p["oracle"]=="qemu_sequence":
            on = p.get("native_available")
            require("runtime" not in p and p.get("scope")==reference_scope and type(on) is bool and
                    available.setdefault(order,on)==on, ("transfer capability",name,p))
        elif p["oracle"]=="qemu":
            check_guest_profile(name,p,["max"],observed)
            require(p.get("scope")==guest_scope and p["probe"]==model[0]["probe"] and
                    p["disabled"]==gate and p["test"]==producer and
                    p["executions"]==count and p["word"]==word and order not in guests, ("transfer guest",name,p))
            guests.add(order)
        else:
            require("runtime" not in p, (name,p))
    require(guests=={order for order,on in available.items() if on}, ("transfer guests",name))
    return word


def check_ordered_group(rows, expected, gate):
    for name in sorted(expected):
        check_ordered_forms(rows[name],name,gate)


def check_ordered_forms(row, name, gate):
    variants = defaultdict(list)
    for probe in row.get("probes", []):
        variants[probe["word"]].append(probe)
    for probes in variants.values():
        check_transfer_evidence(name,probes,gate,16,16,
                                "ordered_reference","ordered_guest",["x0","x1","v0","base","memory128"],
                                producer="native_ordered_memory_test")
    mnemonic = row["mnemonic"]
    require(all((w >> 5) & 31 in (3, 31) for w in variants), ("ordered base", name))
    stack = {w for w in variants if (w >> 5) & 31 == 31}
    variants = {w for w in variants if (w >> 5) & 31 == 3}
    # Single-operation leaves must restore SP and remain above the active
    # stack boundary. Balanced writeback is exercised in a separate function.
    def stack_leaf(word):
        if mnemonic in ("LDAPUR", "STLUR"):
            return not (word & (1 << 20))
        if mnemonic in ("LDAPR", "STLR"):
            return False
        if mnemonic in ("LDIAPP", "STILP"):
            return bool(word & (1 << 12))
        return True
    require(stack == {w | (31 << 5) for w in variants if stack_leaf(w)},
            ("ordered stack variants", name, stack))
    if mnemonic in ("LDAPUR", "STLUR"):
        observed = {(w >> 12) & 511 for w in variants}
        expected = {16, 496}
    elif mnemonic in ("LDAP1", "STL1"):
        observed = {w >> 30 for w in variants}
        expected = {0, 1}
    elif mnemonic in ("LDAPR", "STLR"):
        observed = {w & 31 for w in variants}
        expected = {0, 31}
    else:
        observed = {(w & 31, (w >> 16) & 31) for w in variants}
        expected = {(0,1), (31,1), (0,31)}
        if mnemonic in ("STLP", "STILP"):
            expected.add((31,31))
    require(observed == expected and len(variants) == len(expected),
            ("ordered variants", name, observed))


def check_unprivileged_transfers(rows):
    expected = {k for k, row in rows.items() if "FEAT_LSUI" in row["features"]}
    require(len(expected) == 64, ("LSUI inventory", len(expected)))
    seen = set()
    for name in sorted(expected):
        word = check_transfer_evidence(name,rows[name].get("probes",[]),"requires_lsui",4,1024,
                                       "accessible_memory_sequence","accessible_guest",
                                       ["x0","x1","x2","x3","x4","v0","v1","memory64"],
                                       producer="native_unprivileged_execution_test")
        require(word not in seen, ("duplicate unprivileged transfer", name))
        seen.add(word)


def check_atomic_pairs(rows):
    expected = {k for k, r in rows.items() if r["features"] == "FEAT_LSE128"}
    require(expected == ATOMIC_PAIRS, ("atomic pair inventory", sorted(expected ^ ATOMIC_PAIRS)))
    for name in sorted(expected):
        modes = defaultdict(set)
        for probe in rows[name].get("probes", []):
            if probe["test"] == "native_atomic_pair_execution_test" and probe["oracle"] == "qemu":
                check_guest_profile(name, probe, ["max"], ["x0","x1","x3","x4","memory16"])
                require(probe["disabled"]=="requires_lse128" and probe["executions"]==1
                        and probe["word"] not in modes[probe["byte_order"]], ("atomic pair gate",name))
                modes[probe["byte_order"]].add(probe["word"])
        require(len(modes["le"]) == 4 and modes["le"] == modes["be"],
                ("atomic pair execution", name, modes))


def check_vector_transforms(rows):
    groups = Counter(FEAT_AES=4, FEAT_SHA1=6, FEAT_SHA256=4, FEAT_SHA512=4,
                     FEAT_SM3=7, FEAT_SM4=2)
    found = Counter()
    for name,row in rows.items():
        feature = row["features"]
        if row["group"] != "advsimd" or feature not in groups:
            continue
        found[feature] += 1
        mnemonic = row["mnemonic"]
        indexed = mnemonic.startswith("SM3TT")
        four = mnemonic == "SM3SS1"
        two = mnemonic in {"AESD","AESE","AESIMC","AESMC","SHA1H","SHA1SU1",
                           "SHA256SU0","SHA512SU0","SM4E"}
        layouts = {(1,), (0,)} if two else {(1,2), (0,2), (1,0), (0,0)}
        if four:
            layouts = {(1,2,3), (0,2,3), (1,0,3), (1,2,0), (0,0,0)}
        expected = Counter((regs,lane) for regs in layouts for lane in range(4 if indexed else 1))
        actual = Counter()
        for p in row.get("probes", []):
            w = p["word"]
            require(p["test"]=="native_vector_execution_test" and p["oracle"]=="qemu"
                    and p["scope"]=="vector_intrinsic" and p["executions"]==64 and not w & 31
                    and p["disabled"]=="requires_"+feature[5:].lower(), (name,p))
            regs = tuple((w >> pos) & 31 for pos in ((5,) if two else (5,16,10) if four else (5,16)))
            actual[regs,(w >> 12) & 3 if indexed else 0] += 1
        require(actual==expected, ("vector transforms",name,actual))
    require(found==groups, ("vector transform inventory",found))


def check_vector_logic(rows):
    for name in ("EOR3_VVV16_crypto4", "BCAX_VVV16_crypto4",
                 "RAX1_VVV2_cryptosha512_3", "XAR_VVV2_crypto3_imm6"):
        row = rows[name]
        require(row["features"] == "FEAT_SHA3", name)
        observed = set()
        for case in row.get("probes", []):
            if case["test"] != "native_vector_execution_test":
                continue
            word = case["word"]
            require(case["oracle"] == "qemu" and case["disabled"] == "requires_sha3"
                    and case["executions"] and word & 31 == 0, case)
            observed.add(((word >> 5) & 31, (word >> 16) & 31, (word >> 10) & 63))
        if row["mnemonic"] in ("EOR3", "BCAX"):
            required = {(0,1,2),(1,0,2),(1,2,0),(2,2,1),(1,2,2),(0,0,0)}
        else:
            fields = (0,1,31,32,63) if row["mnemonic"] == "XAR" else (35,)
            required = {(n,m,f) for n,m in ((1,2),(0,2),(1,0),(0,0)) for f in fields}
        require(required <= observed, (name, "missing vector logic", required - observed))


def check_tagged_offsets(rows):
    expected = {(src, units, step) for src in (0,1,31) for units in (0,1,63)
                for step in (0,1,7,15)}
    for name in ("ADDG_64_addsub_immtags", "SUBG_64_addsub_immtags"):
        row = rows[name]
        require(row["features"] == "FEAT_MTE", row["features"])
        observed = {"le":set(), "be":set()}
        for case in row.get("probes", []):
            if case["test"] != "native_elf_cli_test":
                continue
            check_guest_profile(name, case, ["max"], ["x0","x1","nzcv","sp"])
            word = case["word"]
            runtime = case["runtime"]
            require(case["disabled"]=="requires_mte" and word & 31 == 0
                    and runtime.get("tag_masks")==[0,0xffff,0x8421,8,0xaaaa]
                    and runtime.get("nzcv_inputs")==16 and case["executions"]==1280, case)
            observed[case["byte_order"]].add(word)
        require(observed["le"]==observed["be"], ("unpaired tagged offsets",name))
        roles = {((word>>5)&31, (word>>16)&63, (word>>10)&15) for word in observed["le"]}
        require(expected <= roles, (name, "missing tagged offsets", expected - roles))


def check_pointer_arithmetic(rows):
    matched = {}
    executed = Counter()
    seen = set()
    for index, mnemonic in enumerate(("ADDPT","SUBPT","MADDPT","MSUBPT")):
        product = index >= 2
        name = mnemonic + ("_64A_dp_3src" if product else "_64_addsub_pt")
        require(name in rows and rows[name]["features"]=="FEAT_CPA",name)
        if product:
            required = {w | (index-2)<<15 for w in
                        (0x9b620c20,0x9b620020,0x9b627c20,0x9b7f0c20,0x9b620c3f,0x9b600c20)}
        else:
            required = {0x9a022020 | index<<30 | shift<<10 for shift in range(8)}
            required.update(w | index<<30 for w in (0x9a1f23e0,0x9a022000,0x9a002020))
        probes = rows[name].get("probes",[])
        sites = scalar_guest_sites(name,probes,"requires_cpa","pointer_arithmetic_guest",
                                   ["x0","x1","x2","x3","sp","nzcv"], per_word=True)
        require(len(sites)==len(required) and {w for w,_ in sites.values()}==required,name)
        require(not seen.intersection(sites), ("duplicate CPA sites",name))
        seen.update(sites)
        for p in probes:
            if p["oracle"]=="qemu":
                runtime = p["runtime"]
                order = p["byte_order"]
                executed[order] += 1
                if "matched_controls" in runtime:
                    modes = [runtime["matched_controls"]]
                    require("compatible_controls" not in runtime, ("ambiguous CPA fields",name))
                else:
                    modes = runtime.get("compatible_controls")
                    require(isinstance(modes,list) and len(modes)>1, ("CPA candidates",name))
                require(all(type(mode) is int and mode in range(4) for mode in modes)
                        and modes==sorted(set(modes)) and matched.setdefault(order,modes)==modes,
                        ("CPA controls",name,p))
            else:
                require(p.get("controls")==[0,1,2,3], ("checked pointer evidence",name,p))
    require(seen=={f"checked{i}" for i in range(34)}, "CPA guest inventory")
    for order,modes in matched.items():
        require(executed[order]<len(seen) or len(modes)==1, ("ambiguous full CPA suite",order))


def control_words(name, row, gate, calls, *, fault_scope=None, model_calls=8192,
                  producer="native_memory_execution_test"):
    variants = defaultdict(list)
    for p in row.get("probes", []):
        variants[p["word"]].append(p)
    for probes in variants.values():
        counts = {"callback": calls, "integer_model": model_calls}
        if fault_scope:
            counts["qemu"] = 1
            for p in probes:
                if p["oracle"]=="qemu":
                    check_guest_profile(name,p,["max"],["fault_pc","signal","si_code","si_addr"])
                    require(p.get("scope")==fault_scope and
                            (p.get("signal"),p.get("code"))==FAULT_SCOPES[fault_scope],(name,p))
        memory_evidence(name, probes, gate, counts, producer)
    return set(variants)


def check_guarded_stores(rows):
    for i, mnemonic in enumerate(("GCSSTR","GCSSTTR")):
        name = mnemonic+"_64_ldst_gcs"
        require(name in rows and rows[name]["features"]=="FEAT_GCS",name)
        expected = {0xd91f0c00 | i<<12 | operands for operands in (0x20,0x21,0x3ff)}
        words = control_words(name, rows[name], "requires_gcs", 2, fault_scope="guarded_store_fault",
                              producer="native_guarded_store_execution_test")
        require(words==expected, ("guarded store operand coverage", name, words))


def check_atomic_blocks(rows):
    for name, suffix in (("LD64B_64L_memop",""),("ST64B_64L_memop",""),
                         ("ST64BV_64_memop","_V"),("ST64BV0_64_memop","_ACCDATA")):
        require(name in rows and rows[name]["features"]=="FEAT_LS64"+suffix,name)
        expected = {(0,7,7),(2,31,31),(8,0,9),(10,1,1)} if suffix else {
            (0,7,31),(2,31,31),(8,0,31)}
        variants = defaultdict(list)
        for p in rows[name].get("probes",[]):
            if p["oracle"]=="qemu_sequence":
                require(p.get("scope")=="block_registers_and_bytes" and "runtime" not in p
                        and type(p.get("native_available")) is bool
                        and p.get("observed")==["x0-x17","sp","memory64"], ("block reference",name,p))
            variants[p["word"]].append(p)
        for probes in variants.values():
            memory_evidence(name,probes,"requires_ls64"+suffix.lower(),
                            {"callback":3 if suffix else 2, "integer_model":8192,
                             "qemu_sequence":2 if suffix else 1})
        words = set(variants)
        seen = {(w & 31,(w>>5)&31,(w>>16)&31) for w in words}
        require(len(words)==len(expected) and seen==expected,
                ("atomic block operand coverage", name, seen))


def check_tag_transfers(rows):
    expected = {"IRG_64I_dp_2src","LDG_64Loffset_ldsttags"}
    blocks = {op+"_64bulk_ldsttags" for op in ("LDGM","STGM","STZGM")}
    expected.update(blocks)
    for mode in ("post","pre","offset"):
        expected.update(op+"_64S"+mode+"_ldsttags" for op in ("STG","STZG","ST2G","STZ2G"))
        expected.add("STGP_64_ldstpair_"+("off" if mode=="offset" else mode))
    for name in sorted(expected):
        block = name in blocks
        require(name in rows and rows[name]["features"] == ("FEAT_MTE2" if block else "FEAT_MTE"), name)
        probes = rows[name].get("probes", [])
        if block:
            zero = name.startswith("STZGM")
            words = control_words(name, rows[name], "requires_mte2", 2,
                                  fault_scope="tag_block_fault", model_calls=1152 if zero else 656)
            expected_operands = {(1,31),(31,0)} if zero else {(1,0),(31,31)}
            require(len(words)==2 and {(w>>5 & 31,w & 31) for w in words}==expected_operands,
                    ("tag block operands", name))
            continue
        orders = defaultdict(set)
        for p in probes:
            require(p["test"] == "native_memory_execution_test", (name,p))
            if p["oracle"] == "callback":
                require(p["executions"] == (1 if name.startswith("IRG_") else 2)
                        and p["disabled"] == "requires_mte",
                        ("tag callback",name,p))
            else:
                check_guest_profile(name, p, ["max"], ["x0","x1","x2","sp","allocation_tags4","memory64"])
                require(p["oracle"] == "qemu" and p["executions"] == 2
                        and p.get("scope") == "user_allocation_tags_data_registers"
                        and p["disabled"] is None, ("tag mapping",name,p))
            orders[p["oracle"],p["byte_order"]].add(p["word"])
        required = {(oracle,order) for order in ("le","be")
                    for oracle in ("callback","qemu")}
        require(set(orders) == required, ("missing tag evidence",name))
        words = orders["callback","le"]
        require(all(actual == words for actual in orders.values())
                and len(probes) == len(required)*len(words), ("tag word mismatch",name))


def check_tag_arithmetic(rows):
    for name in ("SUBP_64S_dp_2src", "SUBPS_64S_dp_2src", "GMI_64G_dp_2src"):
        row = rows[name]
        require(row["features"] == "FEAT_MTE", row["features"])
        sources = set()
        for probe in row.get("probes", []):
            if probe["test"] != "native_elf_cli_test":
                continue
            require(probe["oracle"] == "qemu" and probe["disabled"] == "requires_mte"
                    and probe["executions"] >= 256, probe)
            word = probe["word"]
            sources.add(((word >> 5) & 31, (word >> 16) & 31, word & 31))
        if name == "GMI_64G_dp_2src":
            expected = {(n, m, d) for n in (0,1,31) for m in (0,1,31) for d in (0,1,31)}
        else:
            expected = {(n, m, d) for n, m in ((0,1), (1,0), (31,1), (0,31), (31,31))
                        for d in (0,31)}
        require(expected <= sources, (name, "missing register roles", expected - sources))


def check_consistent_branches(rows):
    # The integer runner compares X0, X1 and NZCV for every flag combination.
    # The hint's prediction behavior is outside the architectural comparison.
    row = rows["BC_only_condbranch"]
    require(row["features"] == "FEAT_HBC", row["features"])
    conditions = set()
    for probe in row.get("probes", []):
        if probe["test"] != "native_elf_cli_test":
            continue
        require(probe["oracle"] == "qemu" and probe["disabled"] == "requires_hbc"
                and probe["executions"] >= 256, probe)
        conditions.add(probe["word"] & 15)
    require(conditions == set(range(16)), ("missing HBC conditions", conditions))


# Offsets in the independently linked probe functions, after linker relaxation.
LINKED_SITES = {
    "BL_only_branch_imm": {"outer+8"},
    "RET_64R_branch_reg": {"outer+24"},
    "BR_64_branch_reg": {"outer+12","outer+24"},
    "BLR_64_branch_reg": {"outer+72","outer+84"},
    "ADRP_only_pcreladdr": {"probe+0","probe+4"},
    "ADR_only_pcreladdr": {"probe+8","probe+12","probe+28"},
    "LDR_32_loadlit": {"probe+16"},
    "LDRSW_64_loadlit": {"probe+20"},
    "LDR_64_loadlit": {"probe+24"},
}


def check_linked_runtime(rows):
    for name,sites in LINKED_SITES.items():
        require(name in rows and rows[name]["features"]=="unspecified", name)
        relative = name.endswith(("_loadlit","_pcreladdr"))
        fields = (["x0-x7","next_pc"] if relative else
                  ["x0","x1","x2","x19","x29","x30","sp","stack128","next_pc"])
        modes = {"le":{}, "be":{}}
        for p in rows[name].get("probes",[]):
            if p["test"]!=PROBES["pc.le" if relative else "calls0.le"]:
                continue
            check_guest_profile(name,p,["cortex-a53","max"],fields)
            observed = modes[p["byte_order"]]
            require(p["disabled"] is None and p["executions"]==1 and p["probe"] not in observed,
                    ("linked site",name,p))
            observed[p["probe"]] = p["word"]
        require(modes["le"]==modes["be"] and set(modes["le"])==sites, ("linked coverage",name,modes))


def scalar_guest_sites(name, probes, gate, scope, fields, *, per_word=False):
    # Base sequences cannot prove execution of the original word. Require
    # identical sites across both models and exactly the supported guest sites.
    modes = defaultdict(dict)
    available = defaultdict(set)
    for p in probes:
        mode = (p["byte_order"], p["oracle"])
        site = p["probe"]
        require(p["test"]=="native_elf_cli_test" and p["disabled"]==gate
                and p["executions"]>=1024 and site not in modes[mode]
                and ("runtime" in p)==(p["oracle"]=="qemu"), ("scalar guest evidence",name,p))
        if p["oracle"]=="qemu":
            check_guest_profile(name,p,["max"],fields)
            require(p.get("scope")==scope and p["runtime"].get("nzcv_inputs")==16,
                    ("scalar guest flags",name,p))
        if p["oracle"]=="qemu_sequence":
            native = p.get("native_available")
            require(type(native) is bool, ("scalar guest capability",name,p))
            if native:
                available[p["byte_order"]].add(site)
            require(p.get("scope")=="equivalent_sequence",("scalar reference",name,p))
        modes[mode][site] = (p["word"],p["executions"])
    expected = {(order,oracle) for order in ("le","be") for oracle in ("integer_model","qemu_sequence")}
    expected.update((order,"qemu") for order in available)
    require(set(modes)==expected, ("scalar guest modes",name,set(modes)))
    model = modes["le","integer_model"]
    for (order,oracle),sites in modes.items():
        required = model
        if per_word and oracle=="qemu":
            required = {site:value for site,value in model.items() if site in available[order]}
        require(sites==required, ("unpaired scalar guests",name,order,oracle))
    if not per_word:
        require(all(sites==model.keys() for sites in available.values()),
                ("scalar guest capability",name))
    return model


def check_compare_branch_probes(name, probes):
    sites = scalar_guest_sites(name,probes,"requires_cmpbr","compare_branch_guest",["x0","x1","nzcv"])
    for p in probes:
        if p["oracle"]=="qemu_sequence":
            require(p.get("nzcv_inputs")==16, ("compare branch flags",name,p))
    return set(sites)


def check_compare_branches(rows):
    names = [name for name,row in rows.items() if row["features"]=="FEAT_CMPBR"]
    require(len(names)==36, ("compare branch inventory",len(names)))
    seen = set()
    capabilities = set()
    for name in names:
        probes = rows[name].get("probes",[])
        sites = check_compare_branch_probes(name,probes)
        capabilities.add(frozenset(p["byte_order"] for p in probes if p["oracle"]=="qemu"))
        require(not seen.intersection(sites), ("duplicate compare branch sites",name))
        seen.update(sites)
    require(len(capabilities)==1, ("inconsistent CMPBR guest coverage",capabilities))
    require(seen=={f"direct{i}" for i in range(140)}, ("compare branch sites",len(seen)))


def check_integer_runtime(rows, evidence):
    # Calls, register branches and PC-relative operands use separate harnesses.
    # CMPBR uses its own runtime contract paired with the source model.
    expected = {key for key,row in rows.items() if
                (evidence.get(key,{}).get("effects")==INTEGER_EFFECT_TEST and
                 row["features"]!="FEAT_CMPBR" and
                 not key.endswith(("_pcreladdr","_branch_reg")) and key!="BL_only_branch_imm")
                or key in ("MRS_RS_systemmove","MSR_SR_systemmove","NOP_HI_hints")}
    check_runtime_profiles(rows, expected, "native_elf_cli_test", ["x0","x1","nzcv","sp"])


def check_memory_runtime(rows):
    families = {"memop", "comswap", "comswappr", "ldstord", "ldstexclr", "ldstexclp",
                "ldapstl_unscaled", "ldst_immpost", "ldst_immpre", "ldst_pos", "ldst_regoff",
                "ldst_unpriv", "ldst_unscaled", "ldstpair_off", "ldstpair_post", "ldstpair_pre",
                "ldstnapair_offs"}
    gates = {"unspecified":None, "FEAT_LSE":"requires_lse", "FEAT_LOR":"requires_lor",
             "FEAT_LRCPC":"requires_rcpc", "FEAT_LRCPC2":"requires_rcpc2"}
    expected = {k for k,row in rows.items() if row["group"]=="general" and row["features"] in gates
                and k.split("_",2)[-1] in families and not k.startswith(("PRFM_", "PRFUM_"))}
    check_runtime_profiles(rows, expected, "native_memory_execution_test",
                           ["x0","x1","x2","x3_delta","x8","x9","sp","memory48"], gates)


def check_guest_profile(name, probe, cpus, fields):
    order = probe["byte_order"]
    emulator = "qemu-aarch64_be" if order=="be" else "qemu-aarch64"
    runtime = probe.get("runtime", {})
    require(probe["oracle"]=="qemu" and order in ("le","be")
            and runtime.get("environment")=="linux-user"
            and runtime.get("version","").startswith(emulator+" version ")
            and runtime.get("cpus")==cpus and runtime.get("observed")==fields,(name,probe))


def check_runtime_profiles(rows, expected, test, fields, gates=None):
    observed = set()
    for name,row in rows.items():
        modes = {"le":Counter(),"be":Counter()}
        for p in row.get("probes",[]):
            if "runtime" not in p or p["test"]!=test:
                continue
            # Dedicated harnesses validate their own observed fields and input sets.
            if p.get("scope") in ("stage_registers_sequence_memory","user_allocation_tags_data_registers",
                                  "tagged_offset_masks","load_guest","preserved_hint_state",
                                  "pointer_arithmetic_guest","compare_branch_guest","ordered_guest","accessible_guest","descriptor_guest",*FAULT_SCOPES):
                continue
            runtime = p["runtime"]
            order = p["byte_order"]
            cpus = ["cortex-a53","max"] if row["features"]=="unspecified" else ["max"]
            require(name in expected, (name,p))
            check_guest_profile(name, p, cpus, fields)
            if gates is None:
                require(p["executions"]>=256 and p["executions"]%16==0
                        and runtime.get("nzcv_inputs")==16, (name,p))
            else:
                require(p["executions"]==2 and p["disabled"]==gates[row["features"]], (name,p))
            modes[order][runtime_pair_key(p)] += 1
            observed.add(name)
        if name in observed:
            require(modes["le"]==modes["be"], ("unpaired runtime",test,name))
    require(observed==expected, ("runtime inventory",test,sorted(expected^observed)))


def check_register_execution(rows):
    # Match exact feature expressions. Optional extensions with additional
    # preconditions are measured separately, never inferred from these sets.
    for key, row in rows.items():
        family = row["group"], row["features"]
        if family not in {("advsimd", "FEAT_AdvSIMD"), ("float", "FEAT_FP"),
                          ("float", "FEAT_FP16")}:
            continue
        probes = [p for p in row.get("probes", []) if p["oracle"] == "qemu"]
        require(probes, ("missing register execution", key))
        if row["features"] == "FEAT_FP16":
            require(all(p["disabled"] == "requires_fp16" for p in probes),
                    ("missing half precision gate", key))


# The XML inventory supplies the required features independently of the
# production decoder. A profile token may include an older feature level.
GENERAL_EXTENSIONS = {
    "FEAT_"+token.upper(): token for token in (
        "cmpbr", "cpa", "cssc", "gcs", "hbc", "lor", "ls64", "lscp", "lse",
        "lse128", "lsui", "mops", "mte", "mte2", "rprfm", "the", "d128")
}
GENERAL_EXTENSIONS.update({
    "FEAT_CRC32":"crc", "FEAT_FlagM":"flagm", "FEAT_LRCPC":"rcpc",
    "FEAT_LRCPC2":"rcpc2", "FEAT_LRCPC3":"rcpc3", "FEAT_LS64_V":"ls64-v",
    "FEAT_LS64_ACCDATA":"ls64-accdata", "FEAT_PAuth":"pauth", "FEAT_PAuth_LR":"pauth-lr",
})
VECTOR_EXTENSIONS = {
    "FEAT_"+token.upper(): token for token in (
        "fp16", "bf16", "fprcvt", "frintts", "jscvt", "lsui", "faminmax", "lut",
        "aes", "f16f32dot", "f16f32mm", "f16mm", "f8f16mm", "f8f32mm", "fcma",
        "fp8", "fp8dot2", "fp8dot4", "fp8fma", "i8mm", "lsfe", "rdm", "sha1",
        "sha256", "sha3", "sha512", "sm3", "sm4", "pmull")
}
VECTOR_EXTENSIONS.update({"FEAT_LRCPC3":"rcpc3", "FEAT_DotProd":"dotprod", "FEAT_FHM":"fp16fml"})
VECTOR_GROUPS = ("float","fpsimd","advsimd")


def vector_requirements(name, features, word):
    # FP and AdvSIMD are always available in the project's base profile.
    members = [m for m in features.split(" && ") if m not in ("FEAT_FP","FEAT_AdvSIMD")]
    size = (word >> 22) & 3
    if name=="PMULL_asimddiff_L" and size==3:
        members.append("FEAT_PMULL")
    elif (name.partition("_")[0] in ("FCVTZS","FCVTZU","SCVTF","UCVTF") and
          name.endswith(("_asimdshf_C","_asisdshf_C")) and ((word >> 20) & 7)==1):
        # Fixed-point conversions select half precision via immh=001x.
        members.append("FEAT_FP16")
    elif "FEAT_FCMA" in members and size==1:
        # Project policy follows element width. For indexed FCMLA the
        # 2026-03 pseudocode instead tests size=10. See native-artifacts.md.
        members.append("FEAT_FP16")
    return members


PRIOR_LEVEL = {"flagm2":"flagm", "rcpc2":"rcpc", "rcpc3":"rcpc2", "ls64-v":"ls64",
               "ls64-accdata":"ls64-v", "lse128":"lse", "mte2":"mte", "pauth-lr":"pauth"}


def extension_profile(levels, without=None):
    # Disable the entire upper part of an implication chain. Otherwise
    # another token could silently restore the level under test.
    if without:
        disabled = {without}
        for token in levels:
            current = token
            while current in PRIOR_LEVEL:
                current = PRIOR_LEVEL[current]
                if current == without:
                    disabled.add(token)
        levels = levels - disabled
    levels = levels - {PRIOR_LEVEL[t] for t in levels if t in PRIOR_LEVEL}
    return "arm64+"+"+".join(sorted(levels))


@lru_cache(maxsize=None)
def combined_profile(without=None, vector=False):
    levels = (set(VECTOR_EXTENSIONS.values()) | {"rcpc","rcpc2"} if vector else
              set(GENERAL_EXTENSIONS.values()) | {"pcdphint","flagm2"})
    return extension_profile(levels, without)


def profile_cases(name, features, word, group="general"):
    def profile(tokens):
        return "arm64"+"".join("+"+token for token in tokens if token)
    if features=="unspecified" and group=="general":
        if name=="PRFM_P_ldst_pos" and word & 31 == 24:
            yield "arm64+pcdphint","prefetch"
            yield combined_profile(),"prefetch"
            yield "arm64","nop"
            yield combined_profile("pcdphint"),"nop"
        elif name.startswith(("PRFM_", "PRFUM_")):
            for target in ("arm64",combined_profile()):
                yield target,"prefetch" if word & 31 < 24 else "nop"
        else:
            yield "arm64","enabled"
            yield combined_profile(),"enabled"
        return
    vector = group in VECTOR_GROUPS
    extensions = VECTOR_EXTENSIONS if vector else GENERAL_EXTENSIONS
    members = vector_requirements(name,features,word) if vector else features.split(" && ")
    require(all(m in extensions for m in members), (name,features))
    tokens = [extensions[m] for m in members]
    for target in (profile(tokens),combined_profile(vector=vector)):
        yield target,"range_prefetch" if tokens==["rprfm"] else "enabled"
    for index,token in enumerate(tokens):
        disabled = tokens.copy()
        disabled[index] = PRIOR_LEVEL.get(token)
        for target in (profile(disabled),combined_profile(token,vector)):
            yield target,"nop" if token=="rprfm" else "requires_"+token.replace("-","_")


SYSTEM_EXTENSIONS = {
    **{f"FEAT_{token.upper()}": token for token in
       ("bti", "chk", "clrbhb", "cmh", "gcs", "pcdphint", "ras", "sb", "spe",
        "sysinstr128", "sysreg128", "trf", "xs")},
    "FEAT_PAuth":"pauth", "FEAT_PAuth_LR":"pauth-lr", "FEAT_FlagM":"flagm",
    "FEAT_FlagM2":"flagm2", "FEAT_WFxT":"wfxt",
}


@lru_cache(maxsize=None)
def combined_system_profile(without=None):
    levels = set(SYSTEM_EXTENSIONS.values()) | {v for v in PSTATE_WORD_GATES.values() if v}
    return extension_profile(levels, without)


def system_profile_cases(name, features, word):
    if name == "MSR_SI_pstate":
        require(word in PSTATE_WORD_GATES, (name, hex(word)))
        token = PSTATE_WORD_GATES[word]
    elif features in ("unspecified", "FEAT_DGH"):
        # DGH is retained as a semantic hint even with the project's baseline
        # target. This check does not attest to hardware FEAT_DGH behavior.
        token = None
    else:
        require(features in SYSTEM_EXTENSIONS, (name, features))
        token = SYSTEM_EXTENSIONS[features]
    if token == "chk":
        yield "arm64+chk+gcs", "accepted"
        yield combined_system_profile(), "accepted"
        yield "arm64+chk", "nop"
        yield combined_system_profile("gcs"), "nop"
        yield "arm64+gcs", "requires_chk"
        yield combined_system_profile("chk"), "requires_chk"
    elif token:
        yield "arm64+"+token, "accepted"
        yield combined_system_profile(), "accepted"
        lower = PRIOR_LEVEL.get(token)
        for profile in ("arm64" + ("+"+lower if lower else ""), combined_system_profile(token)):
            yield profile, "requires_"+token.replace("-", "_")
    else:
        # A generic unallocated hint is a NOP; known system operations must
        # not silently collapse into it.
        expected = "nop" if name in ("HINT_HM_hints", "NOP_HI_hints") else "accepted"
        yield "arm64", expected
        yield combined_system_profile(), expected


def profile_decoder(build):
    metadata = subprocess.check_output(["ctest","--test-dir",str(build),"--show-only=json-v1",
                                        "-R","^native_arm64_test$"],text=True)
    [test] = json.loads(metadata)["tests"]
    [binary] = test["command"]
    return binary


def check_decoder_profiles(rows, binary):
    cases = []
    scalable_forms = (SVE_LENGTH_FORMS.keys() | SVE_PREDICATE_FORMS.keys() |
                      SVE_PREDICATE_READ_FORMS.keys() | SVE_PREDICATE_LOGIC_FORMS.keys() |
                      SVE_PREDICATE_PERMUTE_FORMS.keys())
    for name,row in rows.items():
        group = row["group"]
        if name not in scalable_forms and group not in ("general", "system", *VECTOR_GROUPS):
            continue
        words = {p["word"] for p in row.get("probes",[])}
        require(words, ("missing profile words",name))
        if name in SVE_PREDICATE_READ_FORMS:
            words = scalable_predicate_read_words(name, range(32))
        elif name in SVE_PREDICATE_PERMUTE_FORMS:
            words = scalable_predicate_permute_words(SVE_PREDICATE_PERMUTE_FORMS[name])
        for word in words:
            if name in scalable_forms:
                profiles = (("arm64", "requires_sve"), ("arm64+sve", "accepted"),
                            (combined_profile()+"+sve", "accepted"))
            elif group == "system":
                profiles = system_profile_cases(name,row["features"],word)
            else:
                profiles = profile_cases(name,row["features"],word,group)
            for profile,expected in profiles:
                cases.append((profile,word,name,expected))
    cases.sort()
    commands = "".join(f"{profile} {word}\n" for profile,word,_,_ in cases)
    observed = subprocess.run([binary,"--probe-profiles"],input=commands,text=True,
                              stdout=subprocess.PIPE,check=True).stdout.splitlines()
    require(len(observed)==len(cases),("profile responses",len(observed),len(cases)))
    checks = defaultdict(list)
    outcomes = {}
    for (profile,word,name,expected),actual in zip(cases,observed):
        valid = actual in ("accepted","nop") if expected=="enabled" else actual==expected
        require(valid, ("decoder profile",name,hex(word),profile,expected,actual))
        require(outcomes.setdefault((word,expected),actual)==actual,
                ("inconsistent decoder profiles",name,hex(word),profile,actual))
        checks[name].append(dict(word=word,profile=profile,outcome=actual))
    for name,records in checks.items():
        if name not in ("HINT_HM_hints", "NOP_HI_hints"):
            require(any(r["outcome"] in ("accepted","prefetch","range_prefetch") for r in records),
                    ("no active operation",name))
        rows[name]["decoder_profiles"] = records
        if name=="FCMLA_advsimd_elt":
            rows[name]["profile_policy"] = "project_element_width_differs_from_2026_03_pseudocode"


def require_general_execution(data, features):
    # The inventory includes only probes whose owning tests passed. Reuse its
    # same-site, same-word pairing rather than counting one-sided executions.
    inventory = data["general_linux_user_max"]["by_feature"]
    for feature in set(features):
        failures = {kind:groups[feature] for kind,groups in inventory.items()
                    if kind!="observed" and feature in groups}
        require(not failures, ("missing paired general execution",feature,failures))
        require(inventory.get("observed",{}).get(feature), ("unknown general feature",feature))


def general_version_feature(expression):
    # XML lists conjunctions in canonical order. Decoder profiles can name
    # their prerequisites in a different order and use shorter spellings.
    if expression == "unspecified":
        return {"base"}
    names = {"FEAT_CRC32": "crc", "FEAT_LRCPC": "rcpc",
             "FEAT_LRCPC2": "rcpc2", "FEAT_LRCPC3": "rcpc3"}
    return {names.get(term, term.removeprefix("FEAT_").lower())
            for term in expression.split(" && ")}


def version_inventory(rows, lookup, generators):
    # Inventory only. An expected encoding alone never establishes a passed
    # version probe, a runtime observation or any semantic coverage stage.
    seen = set()
    forms = defaultdict(list)
    for generate, count in generators:
        before = len(seen)
        for feature, asm, word in generate():
            require(0 <= word < 2**32, ("invalid version word", asm, word))
            require(word not in seen, ("duplicate version word", asm, word))
            seen.add(word)
            matches = lookup(word)
            require(len(matches) == 1, ("ambiguous or missing version form", asm, matches))
            name, = matches
            if rows[name]["group"] == "general":
                expected = general_version_feature(rows[name]["features"])
                parts = feature.split("+")
                require(len(parts) == len(expected) and set(parts) == expected,
                        ("wrong version feature", name, asm, feature, expected))
            forms[name].append(f"{feature}:{word:08x}")
        require(len(seen) - before == count, ("version fixture count", generate.__name__))
    missing = sorted(k for k, row in rows.items() if row["group"] == "general" and k not in forms)
    require(not missing, ("missing general version fixtures", missing))
    return dict(words=len(seen), groups=Counter(rows[k]["group"] for k in forms),
                forms={k: sorted(v) for k, v in forms.items()})


def check_regression(previous, current):
    require(previous["sha256"] == current["sha256"], "different Arm release")
    require(previous["forms"].keys() == current["forms"].keys(), "different inventory")
    field = "generated_version_inventory"
    for name, cases in previous.get(field, {}).get("forms", {}).items():
        retained = current.get(field, {}).get("forms", {}).get(name, [])
        require(set(cases) <= set(retained), ("lost version fixtures", name))
    def dimensions(row):
        # Reports predating byte-order capture only attest to stages.
        return {(p["test"], p["byte_order"], p["oracle"], p.get("transfer", ""))
                for p in row.get("probes", [])
                if "byte_order" in p and "oracle" in p}

    def runtimes(row, *, current=False):
        # Old reports only attest to an ordinal. Once a report records a
        # full case identity, an ordinal alone cannot satisfy that evidence.
        keys = Counter()
        for p in row.get("probes", []):
            if "runtime" not in p:
                continue
            sites = [("case", p["case_id"])] if "case_id" in p else []
            if current or not sites:
                sites.append(("probe", p["probe"]))
            lengths = p["runtime"].get("vector_bits", ())
            states = [(p.get("scope", ""), bits) for bits in lengths]
            if current or not states:
                states.append(("", 0))  # Legacy reports without a width or scope dimension.
            for cpu in p["runtime"].get("cpus", []):
                for site in sites:
                    for state in states:
                        keys[p["test"], p["byte_order"], p["runtime"]["environment"], cpu,
                             runtime_kind(p), p["word"], site, state] += 1
        return keys

    def profiles(row):
        return {(p["profile"],p["word"],p["outcome"]) for p in row.get("decoder_profiles",[])}

    def checks(row):
        return {(p["test"],p["stage"],p["reason"],p["word"])
                for p in row.get("recovery_checks",[])}

    lost = {}
    for name, old in previous["forms"].items():
        new = current["forms"][name]
        missing = old["evidence"].keys() - new["evidence"].keys()
        removed = dimensions(old) - dimensions(new)
        removed.update(checks(old)-checks(new))
        removed.update(profiles(old)-profiles(new))
        removed.update(runtimes(old)-runtimes(new, current=True))
        if old.get("group") == "general":
            before, _ = paired_general_runtimes(old.get("probes", []))
            after, _ = paired_general_runtimes(new.get("probes", []))
            removed.update(("paired_linux_user_max", kind) for kind in before - after)
        if missing or removed:
            lost[name] = (sorted(missing), sorted(removed))
    require(not lost, f"lost stage evidence: {lost}")


def measure(build, result):
    requested = {test for stages in EVIDENCE.values() for test in stages.values()}
    requested.update(PROBES.values())
    requested.update((INTEGER_EFFECT_TEST, RECOVERY_BOUNDARY_TEST))
    subprocess.run(["ctest", "-j2", "--test-dir", str(build), "--no-tests=error",
                    "--output-on-failure", "--output-junit", str(result.resolve()),
                    "-R", "^(" + "|".join(sorted(requested)) + ")$"], check=True,
                   env=dict(os.environ, ABCD_ARM64_EVIDENCE=str(result.resolve().parent),
                            PYTHONOPTIMIZE="0"))
    tests = ET.parse(result).findall(".//testcase")
    passed = {t.attrib["name"] for t in tests if t.get("status") == "run"
              and all(t.find(tag) is None for tag in ("failure", "skipped", "error"))}
    require(passed == requested and len(tests) == len(requested), "missing evidence")
    return passed


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--build", type=Path, help="run linked tests for evidence")
    parser.add_argument("--baseline", type=Path, help="reject per-form evidence loss")
    parser.add_argument("--require-general-execution", action="append", default=[], metavar="FEATURE",
                        help="require paired linux-user/max execution for a general feature group")
    args = parser.parse_args()
    if args.require_general_execution and not args.build:
        parser.error("--require-general-execution needs --build")
    patterns = {}
    rows, reserved = load_spec(args.archive, patterns)
    require(args.output.resolve() != args.archive.resolve(), "archive is read-only")
    passed, evidence, unmatched = set(), EVIDENCE, []
    if args.build:
        with tempfile.TemporaryDirectory(dir=args.output.parent) as tmp:
            passed = measure(args.build, Path(tmp) / "results.xml")
            scalar_words = (Path(tmp)/"scalar_access.txt").read_text().splitlines()
            integer_lines = (Path(tmp)/"integer_effects.txt").read_text().splitlines()
            boundary_lines = (Path(tmp)/"recovery_boundaries.txt").read_text().splitlines()
            evidence, unmatched = link_probes(rows, patterns, Path(tmp),
                                              scalar_words=map(int,scalar_words),
                                              integer_lines=integer_lines,
                                              boundary_lines=boundary_lines)
            check_vector_transfers(rows)
            check_mixed_conversions(rows)
            check_floating_orders(rows)
            check_authenticated_branches(rows)
            check_prefetch(rows)
            check_synchronous_traps(rows)
            check_system_access(rows)
            check_environment(rows)
            check_pointer_hints(rows)
            check_system_controls(rows)
            check_exception_returns(rows)
            check_register_link_sites(rows)
            check_link_operations(rows)
            check_authenticated_loads(rows)
            check_pointer_registers(rows)
            check_lse(rows, evidence)
            check_checked_atomics(rows)
            check_bulk_transfers(rows)
            check_ordered_pairs(rows)
            check_rcpc3(rows)
            check_unprivileged_transfers(rows)
            check_floating_atomics(rows)
            check_packed_lookup(rows)
            check_half_matrix(rows)
            check_half_dot(rows)
            check_absolute_extrema(rows)
            check_float8(rows)
            check_float8_products(rows)
            check_bfloat(rows)
            check_atomic_pairs(rows)
            check_consistent_branches(rows)
            check_pointer_arithmetic(rows)
            check_guarded_stores(rows)
            check_atomic_blocks(rows)
            check_tag_transfers(rows)
            check_tag_arithmetic(rows)
            check_vector_transforms(rows)
            check_vector_logic(rows)
            check_tagged_offsets(rows)
            check_linked_runtime(rows)
            check_compare_branches(rows)
            check_integer_runtime(rows, evidence)
            check_memory_runtime(rows)
            check_register_execution(rows)
            check_scalable_lengths(rows)
            check_scalable_predicates(rows)
            check_scalable_predicate_reads(rows)
            check_scalable_predicate_logic(rows)
            check_scalable_predicate_permute(rows)
            check_decoder_profiles(rows, profile_decoder(args.build))
    from version_profiles import GENERATORS
    data = report(rows, reserved, evidence, passed)
    data["generated_version_inventory"] = version_inventory(rows, encoding_index(patterns), GENERATORS)
    require_general_execution(data,args.require_general_execution)
    data["unmatched_probes"] = unmatched
    if args.baseline:
        check_regression(json.loads(args.baseline.read_text(encoding="utf8")), data)
    with tempfile.TemporaryDirectory(dir=args.output.parent) as tmp:
        staged = Path(tmp) / "matrix.json"
        staged.write_text(json.dumps(data, indent=2, sort_keys=True), encoding="utf8")
        staged.replace(args.output)
    print(len(rows), "canonical forms", Counter(r["status"] for r in rows.values()))
    print("General linux-user/max, paired data orders:",data["general_linux_user_max"]["counts"])
