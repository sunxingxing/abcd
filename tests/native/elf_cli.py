# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Generate and link all ELF inputs locally. Never load system objects as fixtures."""
import array
import hashlib
import json
from functools import lru_cache
import operator
import os
from pathlib import Path
import re
import shutil
import signal
import struct
import subprocess
import sys
import tempfile


def verify_instruction(entry, symbol, offset, word, text_base=0x400000):
    [start] = [int(line.split()[0],16) for line in call(
        "aarch64-linux-gnu-nm","--defined-only",entry).splitlines() if line.endswith(" T "+symbol)]
    pc = start+offset
    call("aarch64-linux-gnu-objcopy","-O","binary","-j",".text",entry,"fault.bin")
    assert pc>=text_base and struct.unpack_from("<I",(root/"fault.bin").read_bytes(),pc-text_base)==(word,)
    return pc


def trace_instruction(emulator, cpu, step, entry, pc, *, syscall_trace=False, arguments=(), fault=True):
    import resource

    def no_core():
        resource.setrlimit(resource.RLIMIT_CORE, (0, 0))

    options = ["-strace"] if syscall_trace else []
    result = subprocess.run([emulator,"-cpu",cpu,step,"-d","cpu","-D","fault.trace",*options,entry,*arguments],
                            cwd=root, capture_output=True, preexec_fn=no_core)
    trace = (root/"fault.trace").read_text()
    pcs = [int(x,16) for x in re.findall(r"\bPC=([0-9a-fA-F]+)",trace)]
    assert pcs.count(pc)==1, (entry,cpu,pc,pcs)
    if fault or result.returncode:
        assert pcs[-1]==pc, (entry,cpu,pc,pcs)
    return result


def trace_fault(emulator, cpu, step, entry, pc, *, syscall_trace=False):
    return trace_instruction(emulator,cpu,step,entry,pc,syscall_trace=syscall_trace)


def call(*args, code=0):
    result = subprocess.run(args, cwd=root, capture_output=True, text=True)
    if result.returncode != code:
        raise RuntimeError((args, result.returncode, result.stdout, result.stderr))
    return result.stdout


def assemble(name, program, arch="armv8-a", *, big=False):
    (root / (name + ".S")).write_text(program, encoding="ascii")
    options = ["-mbig-endian"] if big else []
    call("ccache", "aarch64-linux-gnu-gcc", *options,
         "-Wa,-march=" + arch, "-c", name + ".S", "-o", name + ".o")


def check_assembler(cases, architecture):
    # Keep .inst coverage on older toolchains. If the assembler advertises
    # the feature, every mnemonic must independently produce the exact probe word.
    assembler = "aarch64-linux-gnu-as"
    arch = "-march="+architecture
    (root/"empty.s").write_text(".text\n")
    support = subprocess.run([assembler, arch, "empty.s", "-o", "empty.o"],
                             cwd=root, capture_output=True)
    if support.returncode:
        print(architecture, "assembler cross-check unavailable", support.stderr.decode())
        return
    (root/"cross.s").write_text(".text\n" + "".join(asm+"\n" for _, asm, *_ in cases))
    call(assembler, arch, "cross.s", "-o", "cross.o")
    call("aarch64-linux-gnu-objcopy", "-O", "binary", "-j", ".text", "cross.o", "cross.bin")
    words = struct.unpack(f"<{len(cases)}I", (root/"cross.bin").read_bytes())
    for (word, asm, *_), ref in zip(cases, words):
        assert word == ref, (asm, hex(word), hex(ref))


def function(name, body):
    return f".text\n.global {name}\n.type {name}, %function\n{name}:\n{body}\n.size {name}, .-{name}\n"


def export(path, output, rc=0, profile=None):
    options = ["--target-profile", profile] if profile else []
    result = json.loads(call(cli, "d", "--json", path, "-o", output, "--require-complete", *options, code=rc))
    manifest = json.loads((root / output / "manifest.json").read_text())
    assert result["written"] == sum("source" in row for row in manifest["entries"])
    return manifest["entries"]


def conversion_word(words, to_integer):
    # FMOV must transfer the result to D0 or initialize X0 from D0.
    # Validate both register identities, direction, width and fallthrough.
    first, second, end = words
    assert end == 0xd65f03c0
    if to_integer:
        assert second == 0x9e670000 and first & 1023 == 0
        return first
    assert first == 0x9e660000 and second & 1023 == 0
    return second


def record_differential(obj, rows, baseline, executions, *, branch=False,
                        decisions=(), conversions=None, oracle=None, evidence_name=None,
                        runtime=None, native_available=None, controls=None, stable_sites=False):
    """Join the executed probes to assembler words without trusting abcd offsets."""
    output = os.environ.get("ABCD_ARM64_EVIDENCE")
    if not output:
        return
    if not __debug__:
        raise RuntimeError("coverage requires enabled test assertions")
    assert executions > 0 and (baseline is None or len(rows) == len(baseline))
    order = {1: "le", 2: "be"}[(root/obj).read_bytes()[5]]
    call("aarch64-linux-gnu-objcopy", "-O", "binary", "-j", ".text", obj, "words.bin")
    text = (root/"words.bin").read_bytes()
    symbols = {}
    for line in call("aarch64-linux-gnu-nm", "-S", "--defined-only", obj).splitlines():
        parts = line.split()
        if len(parts) == 4 and parts[2] == "T":
            offset, size, _, name = parts
            assert name not in symbols
            symbols[name] = int(offset, 16), int(size, 16)
    cases = []
    pending = set(decisions)
    transfers = dict(conversions or {})
    for index, row in enumerate(rows):
        off = baseline[index] if baseline is not None else row
        name = row["symbol"]
        assert name == off["symbol"] and "source" in row
        start, size = symbols.pop(name)
        # Longer programs may contain dead code or overwrite a result.
        # Instruction bytes remain little endian under both data orders.
        conversion = None
        if name in transfers:
            assert size == 12 and not branch and name not in pending
            conversion = transfers.pop(name)
            word = conversion_word(struct.unpack_from("<3I", text, start), conversion)
        elif branch or name in pending:
            pending.discard(name)
            # The first instruction is the only decision. Each exit returns
            # a distinct constant, checked against the model or QEMU.
            assert size == 20
            word, *arms = struct.unpack_from("<5I", text, start)
            assert arms == [0xd2800000, 0xd65f03c0, 0xd2800020, 0xd65f03c0]
        else:
            if size != 8:
                continue
            word, end = struct.unpack_from("<II", text, start)
            assert end == 0xd65f03c0
        cases.append(dict(word=word, probe=name, executions=executions,
                          byte_order=order, oracle=oracle or ("integer_model" if branch else "qemu"),
                          disabled=off.get("refused")))
        if stable_sites:
            # Generated symbol numbers are display labels. Match the full
            # assembled fixture body, including both branch arms.
            cases[-1]["case_id"] = hashlib.sha256(text[start:start+size]).hexdigest()
        if controls is not None:
            cases[-1]["controls"] = controls
        if native_available is not None:
            cases[-1]["native_available"] = (bool(native_available[word])
                                              if isinstance(native_available,dict) else native_available)
        if runtime:
            version,profiles,observations = runtime
            cases[-1]["runtime"] = dict(environment="linux-user",version=version,
                                        cpus=[cpu for cpu,count in profiles.items() if index<count],
                                        **observations)
        if conversion is not None:
            cases[-1]["transfer"] = "to_integer" if conversion else "from_integer"
    assert cases and not symbols and not pending and not transfers
    write_evidence(evidence_name or obj, order, cases)
    return order, cases


def write_evidence(obj, order, cases):
    output = os.environ["ABCD_ARM64_EVIDENCE"]
    if not __debug__ or not cases:
        raise RuntimeError("coverage requires checked cases")
    with (Path(output)/(obj + "." + order + ".json")).open("x") as stream:
        json.dump(cases, stream)


def compare_operand_branches(*, local=False):
    # Independent source-level oracle. Do not recode the immediate aliases
    # or exchange source registers as the assembler does.
    relations = dict(eq=operator.eq, ne=operator.ne, gt=operator.gt,
                     ge=operator.ge, lt=operator.lt, le=operator.le,
                     hi=operator.gt, hs=operator.ge, lo=operator.lt, ls=operator.le)
    cases = []
    for width,prefix in ((8,"cbb"),(16,"cbh"),(32,"cb"),(64,"cb")):
        reg = "x" if width == 64 else "w"
        for name in relations:
            operands = [(reg+"1",None),(reg+"zr",0)]
            if width >= 32:
                limits = (1,64) if name in ("ge","hs") else (
                    (-1,62) if name in ("le","ls") else (0,63))
                operands.extend(("#"+str(n),n) for n in (*limits,31))
            for operand,value in operands:
                cases.append((f"{prefix}{name} {reg}0,{operand},1f",width,name,value))
    inputs = sorted({0,1,30,31,32,62,63,64,65,0x8000000080008080,
                     *(2**n+d for n in (7,8,15,16,31,32,63) for d in (-1,0,1)),
                     2**64-1})
    for big in (False, True):
        if big and not shutil.which("qemu-aarch64_be") and not os.environ.get("ABCD_ARM64_EVIDENCE"):
            print("missing qemu-aarch64_be")
            continue
        compare_branch_order(cases, inputs, relations, local, big, backward=False)
        if local:
            compare_branch_order(cases, inputs, relations, local, big, backward=True)
            compare_constrained_returns(inputs, big)


def compare_constrained_returns(inputs, big):
    # On the taken edge the remaining operation observes only fixed bits.
    # Its result must agree with the constant on the other edge.
    cases = []
    for width, prefix in ((8, "cbb"), (16, "cbh"), (32, "cb"), (64, "cb")):
        reg = "x" if width == 64 else "w"
        for op, answer in (("lt", 1), ("ge", 0), ("gt", 0)):
            cases.append((f"{prefix}{op} {reg}0,{reg}zr,1f\nmov x0,#{answer}\nret\n"
                          f"1: ubfx x0,x0,#{width-1},#1\nret", answer))
        if width < 32:
            continue
        for bit in range(1, 6):
            cases.append((f"cblo {reg}0,#{1<<bit},1f\nmov {reg}0,#0\nret\n"
                          f"1: lsr {reg}0,{reg}0,#{bit}\nret", 0))
        for op in ("eq", "ne"):
            taken, fall = f"and {reg}0,{reg}0,#1", f"mov {reg}0,#1"
            if op == "ne":
                taken, fall = fall, taken
            cases.append((f"cb{op} {reg}0,#37,1f\n{fall}\nret\n1: {taken}\nret", 1))
    stem = "constrained-be" if big else "constrained-le"
    code = "".join(function(f"direct{i}", body) for i, (body, _) in enumerate(cases))
    assemble(stem, code, "armv9.6-a", big=big)
    rows = export(stem+".o", stem, profile="arm64+cmpbr")
    for row, (body, result) in zip(rows, cases, strict=True):
        source = (root/stem/row["source"]).read_text()
        assert not row["scalar_projection"]["inputs"], (body, row)
        assert f"return {result}u" in source and "if (" not in source, (body, source)
    if supports_compare_branch(big):
        values = sorted(set(inputs) | {36, 37, 38})
        assemble_branch_driver(cases, values, big)
        guest = run_branch_guest(stem+".o", big, "max")
        assert guest == b"".join(bytes([result])*len(values)**2 for _, result in cases)
        print(stem, len(cases), "forms,", len(guest)*16, "direct guest executions")


def assemble_branch_reference(cases, local, big):
    # Execute only base instructions. Use the source operands before assembly
    # aliases can exchange registers or change the immediate and relation.
    leaves = []
    for i,(_,width,relation,value) in enumerate(cases):
        reg = "x" if width==64 else "w"
        program = ["mrs x5,nzcv", "mov x6,x1"]
        if local:
            program.append("add x0,x0,#1")
        if value is not None:
            program.append(f"mov x1,#{value}")
        if width>=32 and value is not None and relation in ("lo","hs","hi","ls"):
            # Compare the zero-extended operand and signed source immediate
            # as two-limb integers. In particular, #-1 is below *all* unsigned
            # inputs, not a register containing UINT_MAX. Use only N and V
            # from the high subtraction (its Z ignores the low limb).
            if width==32:
                program.append("mov w0,w0")
            program.append("asr x2,x1,#63")
            if relation in ("ls","hi"):
                program.extend(["cmp x1,x0", "sbcs xzr,x2,xzr"])
            else:
                program.extend(["cmp x0,x1", "sbcs xzr,xzr,x2"])
            relation = "ge" if relation in ("hs","ls") else "lt"
        elif width < 32:
            extension = ("s" if relation in ("lt","le","gt","ge") else "u") + (
                "xtb" if width==8 else "xth")
            program.extend([f"{extension} w2,w0", f"{extension} w3,w1", "cmp w2,w3"])
        else:
            program.append(f"cmp {reg}0,{reg}1")
        program.extend([f"cset w0,{relation}", "mov x1,x6", "msr nzcv,x5", "ret"])
        leaves.append(function(f"direct{i}", "\n".join(program)))
    assemble("compare_reference", "".join(leaves), big=big)


def assemble_branch_driver(cases, inputs, big):
    # Link exactly the same caller against either the exported object or
    # independent baseline leaves. Check all flags before any loop arithmetic.
    program = [".text", ".global _start", "_start:", "adr x9,results"]
    for i in range(len(cases)):
        program.extend(["adr x10,inputs", f"mov x11,#{len(inputs)}",
                        "1: ldr x14,[x10],#8", "adr x12,inputs", f"mov x13,#{len(inputs)}",
                        "2: ldr x15,[x12],#8", "mov x16,#0",
                        "3: mov x0,x14", "mov x1,x15", "lsl x17,x16,#28", "msr nzcv,x17",
                        f"bl direct{i}", "mrs x2,nzcv", "cmp x2,x17", "b.ne failed",
                        "cmp x1,x15", "b.ne failed", "cmp x0,#1", "b.hi failed",
                        "cbz x16,4f", "cmp x0,x18", "b.ne failed", "4: mov x18,x0",
                        "add x16,x16,#1", "cmp x16,#16", "b.ne 3b", "strb w0,[x9],#1",
                        "subs x13,x13,#1", "b.ne 2b", "subs x11,x11,#1", "b.ne 1b"])
    size = len(cases)*len(inputs)**2
    program.extend(["adr x1,results", f"ldr x2,={size}", "mov x8,64",
                    "1: mov x0,1", "svc 0", "cmp x0,0", "b.le 2f", "add x1,x1,x0",
                    "subs x2,x2,x0", "b.ne 1b", "mov x0,0", "2: mov x8,93", "svc 0",
                    "failed: mov x0,1", "mov x8,93", "svc 0",
                    ".ltorg", ".balign 8", "inputs:", ".quad "+",".join(map(str,inputs)),
                    ".bss", f"results: .skip {size}"])
    assemble("compare_driver", "\n".join(program)+"\n", big=big)


def run_branch_guest(obj, big, cpu):
    call("aarch64-linux-gnu-ld", "-EB" if big else "-EL", "-static", "-Ttext=0x400000",
         "-o", "compare_guest", "compare_driver.o", obj)
    emulator = "qemu-aarch64_be" if big else "qemu-aarch64"
    return subprocess.check_output([emulator,"-cpu",cpu,"compare_guest"],cwd=root)


def supports_instruction(feature, big, program, offset, arch="armv8-a"):
    # A missing extension is only recognized at the exact test instruction.
    # Once the probe succeeds, failures anywhere in the real suite are fatal.
    emulator = "qemu-aarch64_be" if big else "qemu-aarch64"
    assemble("feature_probe",function("_start",program),arch,big=big)
    call("aarch64-linux-gnu-ld","-EB" if big else "-EL","-static","-Ttext=0x400000",
         "-o","feature_probe","feature_probe.o")
    call("aarch64-linux-gnu-objcopy","-O","binary","-j",".text","feature_probe.o","feature_probe.bin")
    word = struct.unpack_from("<I",(root/"feature_probe.bin").read_bytes(),offset)[0]
    pc = verify_instruction("feature_probe","_start",offset,word)
    import resource
    def no_core():
        resource.setrlimit(resource.RLIMIT_CORE,(0,0))
    result = subprocess.run([emulator,"-cpu","max","feature_probe"],cwd=root,
                            capture_output=True,preexec_fn=no_core)
    if result.returncode == -signal.SIGILL:
        step = "-one-insn-per-tb" if "-one-insn-per-tb" in call(emulator,"-help") else "-singlestep"
        fault = trace_fault(emulator,"max",step,"feature_probe",pc)
        assert fault.returncode == -signal.SIGILL
        print(feature,"unavailable:",call(emulator,"--version").splitlines()[0])
        return False
    result.check_returncode()
    return True


def transfer_capabilities(feature, big, leaves, emulator, *, setup=None):
    # One executable per byte order. argc selects one actual leaf in a fresh
    # process, so an unavailable instruction cannot mask any later variant.
    # Setup may change SP and operand registers, but must preserve X9 (index).
    if setup is None:
        setup = ["sub sp,sp,#256", "add sp,sp,#128", "mov x3,sp", "mov x4,sp",
                 "stp xzr,xzr,[sp]", "stp xzr,xzr,[sp,#16]", "mov x0,#1"]
    dispatch = ["ldr x9,[sp]", "sub x9,x9,#1", *setup,
                "adr x10,1f", "add x10,x10,x9,lsl #3", "br x10", "1:"]
    for name in leaves:
        dispatch.extend([f"bl {name}", "b 2f"])
    dispatch.extend(["2: mov x0,#0", "mov x8,#93", "svc #0"])
    assemble("transfer_dispatch",function("_start","\n".join(dispatch)),big=big)
    entry = "transfer_capabilities"
    call("aarch64-linux-gnu-ld","-EB" if big else "-EL","-static","-Ttext=0x400000",
         "-o",entry,"transfer_dispatch.o",feature+".o")
    symbols = {name:int(address,16) for address,kind,name in
               (line.split() for line in call("aarch64-linux-gnu-nm","--defined-only",entry).splitlines())
               if kind=="T"}
    call("aarch64-linux-gnu-objcopy","-O","binary","-j",".text",entry,"transfer.bin")
    text = (root/"transfer.bin").read_bytes()
    step = "-one-insn-per-tb" if "-one-insn-per-tb" in call(emulator,"-help") else "-singlestep"
    version = call(emulator,"--version").splitlines()[0]
    versions = {}
    for index,(name,(word,_)) in enumerate(leaves.items()):
        pc = symbols[name]
        assert pc>=0x400000 and struct.unpack_from("<I",text,pc-0x400000)==(word,)
        assert word not in versions
        result = trace_instruction(emulator,"max",step,entry,pc,arguments=["x"]*index,fault=False)
        if result.returncode == -signal.SIGILL:
            versions[word] = None
        else:
            result.check_returncode()
            versions[word] = version
    print(feature,version,"available transfer words:",sum(map(bool,versions.values())),len(leaves))
    return versions


def run_leaf_guests(feature, big, driver, leaves, *, arch="armv8-a", cpu="cortex-a53"):
    """Execute reference and supported original leaves under one driver."""
    assemble("transfer_driver",driver,big=big)
    assemble("transfer_reference","".join(function(name,body) for name,(_,body) in leaves.items()),
             arch,big=big)
    emulator = "qemu-aarch64_be" if big else "qemu-aarch64"
    def run(obj,model,*extra):
        call("aarch64-linux-gnu-ld","-EB" if big else "-EL","-static","-o","transfer_guest",
             "transfer_driver.o",obj,*extra)
        return subprocess.check_output([emulator,"-cpu",model,"transfer_guest"],cwd=root)

    reference = run("transfer_reference.o",cpu)
    versions = transfer_capabilities(feature,big,leaves,emulator)
    if not any(versions.values()):
        return reference,None,versions
    # Keep the original object intact. Redirect only unsupported call sites
    # to the same reference bodies; never report those as guest execution.
    missing = {name:body for name,(word,body) in leaves.items() if not versions[word]}
    extra = []
    if missing:
        assemble("transfer_fallback","".join(function("__wrap_"+name,body)
                                               for name,body in missing.items()),arch,big=big)
        extra = ["transfer_fallback.o", *("--wrap="+name for name in missing)]
    actual = run(feature+".o","max",*extra)
    assert len(actual)==len(reference), (feature,big,len(actual),len(reference))
    return reference,actual,versions


def transfer_guests(feature, big, driver, leaves, *, arch="armv8-a", cpu="cortex-a53"):
    reference,actual,versions = run_leaf_guests(feature,big,driver,leaves,arch=arch,cpu=cpu)
    if actual is not None and actual!=reference:
        offset = next(i for i,(a,b) in enumerate(zip(actual,reference)) if a!=b)
        raise AssertionError((feature,big,"guest mismatch at byte",offset))
    return reference,versions


def record_transfer_guests(feature, rows, off, count, versions, observed, sequence):
    if not os.environ.get("ABCD_ARM64_EVIDENCE"):
        return
    order,probes = record_differential(feature+".o",rows,off,count,oracle="qemu_sequence",
                                       evidence_name=sequence,native_available=versions)
    assert {p["word"] for p in probes} == versions.keys()
    guests = [dict(p,oracle="qemu",runtime=dict(environment="linux-user",version=versions[p["word"]],
                   cpus=["max"],observed=observed)) for p in probes if p["native_available"]]
    if guests:
        write_evidence(feature+"_guest",order,guests)


@lru_cache(maxsize=2)
def supports_compare_branch(big):
    return supports_instruction("CMPBR", big,
        "mov x0,#0\ncbeq x0,#0,1f\nbrk #0\n1: mov x8,#93\nsvc #0",4,"armv9.6-a")


def compare_branch_order(cases, inputs, relations, local, big, *, backward):
    # In the local variants the branch is the only consumer of the
    # temporary. Aliases may place it in either encoded operand.
    stem = "backward" if backward else "local" if local else "direct"
    prefix = "add x0,x0,#1\n" if local else ""
    def body(text):
        if backward:
            # Put the taken arm before the comparison without creating a loop.
            assert text.endswith(",1f")
            return "b 2f\n1: mov x0,#1\nret\n2: "+prefix+text[:-1]+"b\nmov x0,#0\nret"
        return prefix+text+"\nmov x0,#0\nret\n1: mov x0,#1\nret"
    code = "".join(function(f"direct{i}", body(text)) for i,(text,*_) in enumerate(cases))
    folder = stem+("-be" if big else "-le")
    assemble(stem,code,"armv9.6-a",big=big)
    if backward:
        # These leaves are contiguous. Only imm9 may differ at the two
        # decision sites, even when assembly swaps the source registers.
        def words(obj, stride, position):
            call("aarch64-linux-gnu-objcopy","-O","binary","-j",".text",obj,"layout.bin")
            raw = (root/"layout.bin").read_bytes()
            return struct.unpack(f"<{len(cases)*stride}I",raw)[position::stride]
        forward = words("local.o",6,1)
        reverse = words("backward.o",7,4)
        for left,right in zip(forward,reverse,strict=True):
            assert (left >> 5) & 511 == 3 and (right >> 5) & 511 == 509
            assert left ^ right == (3 ^ 509) << 5
    off = export(stem+".o",folder+"-off",3,profile="arm64+hbc")
    assert len(off)==len(cases) and all(r.get("refused")=="requires_cmpbr" for r in off)
    rows = export(stem+".o",folder+"-on",profile="arm64+cmpbr")
    assert [r["symbol"] for r in rows] == [f"direct{i}" for i in range(len(cases))]
    for row, (text, width, relation, immediate) in zip(rows, cases):
        source = (root/(folder+"-on")/row["source"]).read_text()
        invariant = ((immediate == 0 and relation in ("hs", "lo")) or
                     (immediate == -1 and relation == "ls"))
        if invariant:
            assert f"return {int(relation == 'hs')}ull;" in source and "if (" not in source, source
        elif local:
            definition = re.search(r"\b(value\d+) = result \+ 1ull;", source)
            assert definition and re.search(r"if \([^\n]*\b"+definition[1]+r"\b",source[definition.end():]), source
        if relation in ("gt", "ge", "lt", "le"):
            cast = {8: "static_cast<signed char>", 16: "short",
                    32: "int", 64: "static_cast<long long>"}[width]
            assert cast+"(" in source and " ^ " not in source, (text, source)
        registers = (0, 1) if immediate is None else (0,)
        # The source relation is independent of the assembler alias. Neither
        # adding one nor wrapping can move an unsigned value below zero.
        if invariant:
            registers = ()
        assert row.get("scalar_projection") == {
            "inputs": [{"register": reg, "bits": max(32, width)}
                       for reg in registers],
            "result_register": 0, "result_bits": 64,
        }, (text, row)
    cpp = """#include <cstdio>
using u32=unsigned;
using u64=unsigned long long;
struct RegisterState { u64 x0,x1; bool n,z,c,v; };
"""
    cpp += "\n".join((root/(folder+"-on")/row["source"]).read_text() for row in rows)
    cpp += "\nint main(){void (*cases[])(RegisterState&)={"+",".join(r["id"] for r in rows)+"};\n"
    cpp += "const u64 inputs[]={"+",".join(str(x)+"ull" for x in inputs)+"};\n"
    cpp += """for(auto run:cases) for(auto a:inputs) for(auto b:inputs) {
    unsigned decision=0;
    for(unsigned f=0;f<16;++f) {
    RegisterState s{a,b,bool(f&8),bool(f&4),bool(f&2),bool(f&1)};
    run(s);
    if(s.x0>1 || s.x1!=b || (s.n*8+s.z*4+s.c*2+s.v)!=f) return 1;
    if(f && decision!=s.x0) return 2;
    decision=s.x0;
    }
    std::putchar(int(decision));
    }}
"""
    (root/"direct.cc").write_text(cpp)
    call("ccache",sys.argv[2],"-std=c++20","-O2","-c","direct.cc","-o","direct-host.o")
    call(sys.argv[2],"direct-host.o","-o","direct-host")
    actual = subprocess.check_output([root/"direct-host"],cwd=root)
    assemble_branch_reference(cases, local, big)
    assemble_branch_driver(cases, inputs, big)
    reference = run_branch_guest("compare_reference.o",big,"cortex-a53")
    assert len(reference)==len(actual)
    native = supports_compare_branch(big)
    if native:
        guest = run_branch_guest(stem+".o",big,"max")
        assert guest==actual, folder
    count = 0
    for text,width,name,value in cases:
        def narrow(n):
            n %= 1 << width
            if name in ("gt","ge","lt","le") and n >= 1 << (width-1):
                n -= 1 << width
            return n
        for a in inputs:
            for b in inputs:
                expected = relations[name](narrow(a + int(local)), narrow(b) if value is None else value)
                assert actual[count] == expected == reference[count], (text,a,b,expected,reference[count])
                count += 1
    assert count == len(actual)
    if not local and os.environ.get("ABCD_ARM64_EVIDENCE"):
        order, probes = record_differential("direct.o", rows, off, len(inputs)**2, branch=True)
        if native:
            emulator = "qemu-aarch64_be" if big else "qemu-aarch64"
            version = call(emulator,"--version").splitlines()[0]
            record_differential("direct.o", rows, off, len(inputs)**2, branch=True, oracle="qemu",
                                evidence_name="compare_guest",
                                runtime=(version,{"max":len(rows)},dict(nzcv_inputs=16,
                                         observed=["x0","x1","nzcv"])))
        write_evidence("compare_sequence", order,
                       [dict(p, oracle="qemu_sequence", nzcv_inputs=16, native_available=native) for p in probes])
    print("Compare branches:",folder,len(cases),"forms,",count,"model and sequence comparisons,",
          count * 16 if native else 0,"direct guest executions")


def compare_tagged_offsets():
    for big, emulator in ((False,"qemu-aarch64"),(True,"qemu-aarch64_be")):
        if not shutil.which(emulator) and not os.environ.get("ABCD_ARM64_EVIDENCE"):
            print("missing", emulator)
            continue
        compare_tagged_order(big, emulator)


def compare_tagged_order(big, emulator):
    folder = "offsets-be" if big else "offsets-le"
    forms = [f"{op} x0,{src},#{amount},#{step}"
             for op in ("addg","subg") for src in ("x0","x1","sp")
             for amount in (0,16,1008) for step in (0,1,7,15)]
    assemble("tagged", "".join(function(f"tag{i}", form+"\nret")
                                for i,form in enumerate(forms)), "armv8.5-a+memtag", big=big)
    off = export("tagged.o",folder+"-off",3)
    assert all(row["refused"] == "requires_mte" for row in off)
    rows = export("tagged.o",folder,profile="arm64+mte")
    assert [row["symbol"] for row in rows] == [f"tag{i}" for i in range(len(forms))]
    assert all("scalar_projection" not in row for row in rows)
    assemble("tag_sp", "".join(function(f"write{i}", body+"\nret") for i,body in
                                 enumerate(("addg sp,sp,#0,#0","subg sp,x0,#16,#1"))),
             "armv8.5-a+memtag", big=big)
    refused = export("tag_sp.o",folder+"-sp",3,profile="arm64+mte")
    assert [r["refused"] for r in refused] == ["unproven_stack_tag"]*2, refused

    # Linux PR_SET_TAGGED_ADDR_CTRL supplies an inclusion mask. Run a fresh
    # process per mask and use its actual SP for the host comparison.
    masks = (0,0xffff,0x8421,8,0xaaaa)
    vectors = [(0xa0ffffffffffffff | tag << 56, (15-tag) << 56, flags << 28)
               for tag in range(16) for flags in range(16)]
    size = len(forms)*len(vectors)*32
    guest = [".text", ".global _start", "_start:", "adr x20,results"]
    for i in range(len(forms)):
        guest.extend(["adr x21,inputs", f"mov x22,#{len(vectors)}", "1:",
                      "ldp x0,x1,[x21],#16", "ldr x2,[x21],#8", "msr nzcv,x2",
                      f"bl tag{i}", "mrs x2,nzcv", "mov x3,sp", "stp x0,x1,[x20],#16",
                      "stp x2,x3,[x20],#16", "subs x22,x22,#1", "b.ne 1b"])
    guest.extend(["mov x0,#1","adr x1,results",f"ldr x2,={size}","mov x8,#64","svc #0",
                  "mov x0,#0","2: mov x8,#93","svc #0",".ltorg",".balign 8","inputs:"])
    guest.extend(f".quad {a},{b},{c}" for a,b,c in vectors)
    guest.extend([".bss",".balign 16","results:",f".skip {size}"])
    cpp = """
#include <cstdio>
#include "abcd/arm64/tagged_address.h"
using u64 = unsigned long long;
struct RegisterState { u64 x0,x1,nzcv,sp; abcd::arm64::TagControl tag_control; };
"""
    cpp += "\n".join((root/folder/r["source"]).read_text() for r in rows)
    cpp += "\nvoid (*run[])(RegisterState&)={" + ",".join(r["id"] for r in rows) + "};\n"
    cpp += """
int main() {
    u64 sp, allowed;
    if (std::scanf("%llu%llu",&sp,&allowed)!=2) return 1;
    for (auto fn : run) for (u64 tag=0; tag<16; ++tag) for (u64 f=0; f<16; ++f) {
        RegisterState s{0xa0ffffffffffffffull | (tag<<56), (15-tag)<<56, f<<28, sp,
                        {true, static_cast<std::uint16_t>(~allowed)}};
        fn(s);
        u64 out[]{s.x0,s.x1,s.nzcv,s.sp};
        std::fwrite(out,8,4,stdout);
    }
}
"""
    (root/"tags.cc").write_text(cpp)
    include = Path(__file__).resolve().parents[2]/"include"
    call("ccache",sys.argv[2],"-std=c++20","-O2","-I",str(include),"-c","tags.cc","-o","tags.o")
    call(sys.argv[2],"tags.o","-o","tags-host")
    for mask in masks:
        init = ["mov x0,#55",f"ldr x1,={1 | (mask<<3)}","mov x2,#0","mov x3,#0","mov x4,#0",
                "mov x8,#167","svc #0","cbnz x0,2f"]
        assemble("tag_driver","\n".join(guest[:3]+init+guest[3:])+"\n", big=big)
        call("aarch64-linux-gnu-ld","-EB" if big else "-EL","-static","-o","tag-guest","tag_driver.o","tagged.o")
        expected = subprocess.check_output([emulator,"-cpu","max","tag-guest"],cwd=root)
        assert len(expected) == size
        if big:
            values = array.array("Q", expected)
            values.byteswap()
            expected = values.tobytes()
        sp = struct.unpack_from("<Q",expected,24)[0]
        actual = subprocess.check_output([root/"tags-host"],input=f"{sp} {mask}\n".encode(),cwd=root)
        assert len(actual) == size
        for offset in range(0,size,32):
            i,j = divmod(offset//32,len(vectors))
            assert expected[offset:offset+32] == actual[offset:offset+32], (mask,forms[i],vectors[j])
    version = call(emulator,"--version").splitlines()[0]
    observations = dict(observed=["x0","x1","nzcv","sp"],nzcv_inputs=16,tag_masks=list(masks))
    record_differential("tagged.o", rows, off, len(vectors)*len(masks),
                        runtime=(version, {"max":len(rows)}, observations))
    print("QEMU tagged offsets:", len(forms)*len(vectors)*len(masks), "snapshots")


def integer_guest(obj, order, cpu, count, vectors):
    """Return a native-order register trace from this guest's actual entry SP."""
    big = order=="be"
    name = "oracle_"+order+"_"+cpu
    setup = [".text", ".global _start", "_start:", "adr x20,results",
             "mov x23,sp", "stp x23,xzr,[x20],#16"]
    for i in range(count):
        setup.extend(["adr x21,inputs", f"mov x22,#{len(vectors)}", "1:",
                      "ldp x0,x1,[x21],#16", "ldr x2,[x21],#8", "msr nzcv,x2",
                      f"bl probe{i}", "mrs x2,nzcv", "cmp sp,x23", "b.ne bad_stack",
                      "stp x0,x1,[x20],#16", "str x2,[x20],#8", "subs x22,x22,#1", "b.ne 1b"])
    size = 24*len(vectors)*count
    setup.extend(["mov x0,#1", "adr x1,results", f"ldr x2,={size+16}", "mov x8,#64",
                  "svc #0", "mov x0,#0", "mov x8,#93", "svc #0", "bad_stack:",
                  "mov x0,#1", "mov x8,#93", "svc #0", ".ltorg", ".balign 8", "inputs:"])
    setup.extend(f".quad {a},{b},{flags<<28}" for a,b,flags in vectors)
    setup.extend([".bss", ".balign 8", "results:", f".skip {size+16}"])
    assemble(name, "\n".join(setup)+"\n", big=big)
    call("aarch64-linux-gnu-ld", "-EB" if big else "-EL", "-static", "-o", name, name+".o", obj)
    emulator = "qemu-aarch64_be" if big else "qemu-aarch64"
    raw = subprocess.check_output([emulator,"-cpu",cpu,name], cwd=root)
    assert len(raw)==size+16, (order,cpu,len(raw),size)
    registers = array.array("Q",raw)
    if big != (sys.byteorder=="big"):
        registers.byteswap()
    assert registers[0] and registers[0]%16==0 and registers[1]==0
    return registers[0],memoryview(registers).cast("B")[16:]


def integer_profiles(forms, program, rows, baseline, base_count, vectors, decisions):
    # Register-only functions must lower identically in both data orders.
    # Check this before reusing the compiled host translation.
    masks = {}
    for a,b,flags in vectors:
        masks.setdefault((a,b),set()).add(flags)
    assert masks and all(flags==set(range(16)) for flags in masks.values())
    for order in ("le","be"):
        big = order=="be"
        if big:
            if not shutil.which("qemu-aarch64_be") and not os.environ.get("ABCD_ARM64_EVIDENCE"):
                print("No big-endian QEMU for integer state comparison")
                continue
            assemble("integer_be",program,INTEGER_ARCH,big=True)
            obj = "integer_be.o"
            off = export(obj,"integer-be-base",3)
            current = export(obj,"integer-be-output",profile=INTEGER_PROFILE)
            for ref,other in zip(baseline,off,strict=True):
                assert (ref["symbol"],ref.get("refused"))==(other["symbol"],other.get("refused"))
            for ref,other in zip(rows,current,strict=True):
                assert ref["symbol"]==other["symbol"] and ref["id"]==other["id"]
                assert ref.get("scalar_projection")==other.get("scalar_projection")
                assert ((root/"integer-output"/ref["source"]).read_bytes()==
                        (root/"integer-be-output"/other["source"]).read_bytes()),ref["symbol"]
        else:
            obj,off,current = "integer.o",baseline,rows
        version = call("qemu-aarch64_be" if big else "qemu-aarch64","--version").splitlines()[0]
        profiles = {}
        for cpu,count in (("cortex-a53",base_count),("max",len(forms))):
            sp,expected = integer_guest(obj,order,cpu,count,vectors)
            actual = subprocess.check_output([root/"integer-host",str(sp),str(count)],cwd=root)
            assert len(actual)==len(expected)
            if expected!=actual:
                offset = next(i for i in range(0,len(actual),24) if expected[i:i+24]!=actual[i:i+24])
                i,j = divmod(offset//24,len(vectors))
                raise AssertionError((order,cpu,forms[i],vectors[j],expected[offset:offset+24].hex(),
                                      actual[offset:offset+24].hex()))
            for i,outcomes in decisions.items():
                if i<count:
                    values = {struct.unpack_from("<Q",expected,24*(i*len(vectors)+j))[0]
                              for j in range(len(vectors))}
                    assert values==outcomes,(order,cpu,forms[i],values)
            profiles[cpu] = count
            print("QEMU integer differential:",order,cpu,count,"forms,",len(actual)//24,"comparisons")
        record_differential(obj,current,off,len(vectors),decisions=[f"probe{i}" for i in decisions],
                            evidence_name="integer.o",stable_sites=True,runtime=(version, profiles, dict(
                                nzcv_inputs=16, observed=["x0","x1","nzcv","sp"])))


INTEGER_ARCH = "armv8.8-a+cssc+memtag"
INTEGER_PROFILE = "arm64+flagm2+cssc+crc+hbc+mte"


def compare_integer_execution():
    # Compare X0, X1 (including upper zeros of W writes) and all outgoing flags.
    forms = []
    for reg, bits in (("w", 32), ("x", 64)):
        for op in ("add", "adds", "sub", "subs", "and", "ands", "bic", "bics",
                   "orr", "orn", "eor", "eon"):
            shifts = ("lsl", "lsr", "asr")
            if not op.startswith(("add", "sub")):
                shifts += ("ror",)
            for shift in shifts:
                for distance in (1, bits - 1):
                    forms.append(f"{op} {reg}0,{reg}0,{reg}1,{shift} #{distance}")
        for op in ("and", "ands", "orr", "eor"):
            for mask in (0xff, 0x80000001 if bits == 32 else 0x8000000000000001):
                forms.append(f"{op} {reg}0,{reg}0,#{mask}")
        for op in ("movz", "movn", "movk"):
            for shift in range(0, bits, 16):
                forms.append(f"{op} {reg}0,#0x8123,lsl #{shift}")
        for op in ("madd", "msub"):
            forms.append(f"{op} {reg}0,{reg}0,{reg}1,{reg}0")
        for op in ("adc", "adcs", "sbc", "sbcs"):
            forms.extend([f"{op} {reg}0,{reg}0,{reg}1", f"{op} {reg}zr,{reg}0,{reg}1"])
            forms.extend([f"{op} {reg}0,{reg}zr,{reg}0", f"{op} {reg}0,{reg}0,{reg}zr",
                          f"{op} {reg}0,{reg}zr,{reg}zr"])
        for op in ("ccmp", "ccmn"):
            for index, cond in enumerate("eq ne cs cc mi pl vs vc hi ls ge lt gt le al nv".split()):
                for rhs in (reg+"1", "#0", "#31"):
                    forms.append(f"{op} {reg}0,{rhs},#{15-index},{cond}")
        for op in ("udiv","sdiv","lslv","lsrv","asrv","rorv"):
            forms.append(f"{op} {reg}0,{reg}0,{reg}1")
        for op in ("rbit","rev16","rev","clz","cls"):
            forms.append(f"{op} {reg}0,{reg}0")
        if bits == 64:
            forms.append("rev32 x0,x0")
        for op in ("sbfm", "bfm", "ubfm"):
            for r, s in ((0, 0), (0, bits-1), (bits-1, bits-1), (bits-1, 0),
                         (4, 11), (bits-8, 6), (bits-8, bits-9)):
                forms.append(f"{op} {reg}0,{reg}1,#{r},#{s}")
            forms.append(f"{op} {reg}0,{reg}0,#12,#7")
        for shift in (0, 1, bits//2, bits-1):
            forms.append(f"extr {reg}0,{reg}0,{reg}1,#{shift}")
        for op in ("csel", "csinc", "csinv", "csneg"):
            for cond in "eq ne cs cc mi pl vs vc hi ls ge lt gt le al nv".split():
                forms.append(f"{op} {reg}0,{reg}0,{reg}1,{cond}")
        for op in ("add", "sub"):
            for extension in ("uxtb","uxth","uxtw","sxtb","sxth","sxtw"):
                for distance in (0, 4):
                    forms.append(f"{op} {reg}0,{reg}0,w1,{extension} #{distance}")
    for op in ("smaddl", "smsubl", "umaddl", "umsubl"):
        forms.append(f"{op} x0,w0,w1,x0")
    for op in ("smulh", "umulh"):
        forms.extend([f"{op} x0,x0,x1", f"{op} x0,x1,x0", f"{op} x0,x0,x0",
                      f"{op} x0,xzr,x1", f"{op} x0,x0,xzr", f"{op} xzr,x0,x1",
                      f"{op} x0,x0,x1\nlsr x0,x0,#3"])
    for reg in ("w","x"):
        forms.extend(f"{op} {reg}0,{reg}1,{reg}1" for op in ("subs","sbcs","bics"))
        forms.extend(f"ccmp {reg}1,{reg}1,#{fallback},eq\nmrs x0,nzcv" for fallback in (6,9))
        forms.append(f"subs {reg}0,{reg}1,{reg}1,lsl #1")
    # Chains consume the previous flags, including writes to the zero register.
    forms.extend([
        "ngcs w0, w1",
        "adcs x0, x0, x1\nadc x0, x0, x1",
        "sbcs x0, x0, x1\nsbc x0, x0, x1",
        "adcs x0, x0, x1\nsbcs x0, x0, x1",
        "ngcs x0, x1\nngc x0, x0",
        "adcs x0, xzr, x1\nsbc x0, x0, xzr",
        "adcs xzr, x0, x1\nsbc x0, x1, x0",
        "adcs x1, x0, x1\nsbc x0, x1, x1",
        "adcs w0, w0, w1\nsbcs w0, w0, w1\nadc w0, w0, w1",
        "adcs x0, x0, x1\nadcs x0, x0, x1\nsbcs x0, x0, x1\nngcs x0, x0",
        "adcs w0, w0, w1\nngc x0, xzr\nadc x0, x0, x1",
        "ccmp x0, x1, #0, eq\nadc x0, x0, x0",
        "ccmp x0, #1, #10, cs\ncsel x0, x1, x0, pl",
        "ccmn x0, x1, #4, vc\nadc x0, x1, x0",
        "ccmn x0, #1, #5, mi\ncsel x0, x1, x0, vs",
        "ccmp w0, w1, #8, hs\nadc w0, w0, w0",
        "ccmp x0, x1, #0, hi\nccmp x0, #1, #0, eq\nadc x0, xzr, xzr",
        "ccmp x0, x1, #2, ge\nccmn x0, x1, #0, le\ncsel x0, x1, x0, cs",
        "ccmn x0, x1, #7, lt\nadc x0, x0, xzr",
        "ccmp w0, #31, #1, le\ncsel w0, w1, wzr, lo",
        "ccmp x0, x1, #15, al\nadc x0, x1, x1",
        "ccmp x0, x1, #0, gt\nccmp x0, #7, #0, gt\nccmp x1, #3, #0, eq\nadc x0, x0, x1",
        "ccmn x0, #0, #13, ne\ncsel x0, x1, x0, mi",
    ])
    # Verify the selected layout as well as its executable effects. Every
    # loop has a bounded input in the assembly itself.
    layouts = [
        # Backward jumps in a DAG are not loop latches. Both arms enter
        # a shared suffix stored before either arm's final instruction.
        ("cbz x0,1f\nadd x0,x0,#1\nb 2f\n3: eor x0,x0,x1\nb 4f\n1: sub x0,x0,#3\nb 3b\n2: add x0,x0,#17\nb 3b\n4: add x0,x0,#5",
         ("if (", "} else {"), ("goto ", "block_", "while (", "for (;;)")),
        # Reorder both arms without breaking short-circuit evaluation.
        ("cbz x0,1f\ncbz x1,1f\nadd x0,x0,#1\nb 2f\n3: eor x0,x0,x1\nb 4f\n1: sub x0,x0,#3\nb 3b\n2: add x0,x0,#17\nb 3b\n4: add x0,x0,#5",
         (" && ", "} else {"), ("goto ", "block_", "    if (")),
        ("add x0,x0,#2\ncbz x0,5f\ncbz x1,1f\n5: tbz x0,#3,1f\nadd x0,x0,#1\nb 2f\n3: eor x0,x0,x1\nb 4f\n1: sub x0,x0,#3\nb 3b\n2: add x0,x0,#17\nb 3b\n4: add x0,x0,#5",
         (" && ", " || ", "} else {"), ("goto ", "block_", "    if (")),
        # The reordered early return selects the opposite predicate polarity.
        ("cbz x0,1f\ncbz x1,1f\nadd x0,x0,#1\nb 2f\n3: eor x0,x0,x1\nb 4f\n1: ret\n2: add x0,x0,#17\nb 3b\n4: add x0,x0,#5",
         (" || ", "    return result;", "value5 = value8 ^ input1;"), ("goto ", "block_", "} else {")),
        # The compound exit skips the outer latch but still reaches adds.
        # A local break or a return from the function would both be wrong.
        ("mov x1,#2\n1: cbz x1,4f\nmov x0,#2\n2: cbz x0,3f\nb.eq 4f\nb.mi 4f\nsub x0,x0,#1\nb 2b\n3: sub x1,x1,#1\nadd x0,x0,#5\nb 1b\n4: adds x0,x0,#9",
         ("[&s] {", "while (", "(s.z) || (s.n)", "}();", "add_flags("),
         ("goto ", "block_", "break;")),
        # Physical permutation of one straight path, with noncommuting
        # operations so the wrong traversal changes execution.
        ("b 2f\n1: eor x0,x0,x1\nb 3f\n2: add x0,x0,#1\nb 1b\n3: sub x0,x0,#3",
         ("value4 = result + 1ull;", "value2 = value4 ^ input1;", "result = value2 - 3ull;"),
         ("if (", "goto ", "block_", "while (", "for (;;)")),
        # The early taken edge and the first-arm delimiter reach the same
        # exclusive stop. The untaken path must still execute the suffix.
        ("cbz x0,1f\nadd x0,x0,#3\ncbz x1,2f\nsub x0,x0,x1\nb 2f\n1: mov x0,#9\n2: add x0,x0,#5",
         ("} else {", "    if ("), ("goto ", "block_")),
        ("tbnz x0,#1,1f\nadd x0,x0,#2\ntbz x1,#0,2f\ncbz x0,2f\nsub x0,x0,#5\nb 2f\n1: mov x0,#3\n2: eor x0,x0,x1",
         ("} else {", " && "), ("goto ", "block_")),
        # A terminal sibling has a different completion. It must remain
        # a private early return, never an else arm with a normal join.
        ("cbz x0,1f\nadd x0,x0,#3\ncbz x1,2f\nsub x0,x0,x1\nb 2f\n1: ret\n2: add x0,x0,#5",
         ("if ((result == 0)) {", "    return result;"), ("goto ", "block_", "} else {")),
        # Both paths of the nested decision end at the outer closing jump.
        ("cbz x0,1f\nadd x0,x0,#3\ncbz x1,2f\nsub x0,x0,x1\n2: b 3f\n1: mov x0,#9\n3: add x0,x0,#5",
         ("} else {", "    if ("), ("goto ", "block_")),
        # An entry from outside the arm must still execute the jump.
        ("cbz x1,2f\ncbz x0,1f\nadd x0,x0,#3\n2: b 3f\n1: mov x0,#9\n3: add x0,x0,#5",
         ("goto ",), ("} else {",)),
        ("cbz x0,1f\nadd x0,x0,x1\n1: nop", ("if (",), ("goto ", "block_")),
        ("b.eq 1f\nadd x0,x0,#3\nb 2f\n1: sub x0,x0,#7\n2: nop",
         ("} else {",), ("goto ",)),
        ("tbz x0,#3,1f\ncbz x1,1f\nsub x0,x0,x1\n1: nop",
         (" && ",), ("goto ", "    if (")),
        ("mov x1,#3\n1: add x0,x0,#1\nsub x1,x1,#1\ncbnz x1,1b",
         ("do {", "} while ("), ("goto ",)),
        ("mov x1,#4\n1: tbz x0,#0,2f\nadd x0,x0,#3\nb 3f\n2: sub x0,x0,#1\n3: subs x1,x1,#1\nb.ne 1b",
         ("do {", "} else {", "} while ("), ("goto ",)),
        ("mov x1,#3\n1: cbz x0,2f\nsub x0,x0,#1\nsub x1,x1,#1\ncbnz x1,1b\n2: nop",
         ("do {", "break;"), ("goto ",)),
        ("mov x1,#3\n1: cbz x1,2f\nadd x0,x0,#1\nsub x1,x1,#1\nb 1b\n2: nop",
         ("while (",), ("goto ", "do {")),
        ("mov x1,#3\n1: cbz x1,2f\ncbz x0,2f\ntbz x0,#5,2f\nsub x1,x1,#1\nsub x0,x0,#1\nb 1b\n2: nop",
         ("while (", " && "), ("goto ", "break;")),
        ("mov x1,#4\n1: subs x1,x1,#1\nb.eq 2f\ncbz x0,2f\nadd x0,x0,#1\nb 1b\n2: nop",
         ("for (;;)", " || ", "break;"), ("goto ",)),
        ("mov x1,#3\n1: cbz x1,2f\nsub x1,x1,#1\ntbz x0,#4,1b\nadd x0,x0,#1\nb 1b\n2: nop",
         ("while (", "continue;"), ("goto ",)),
        ("mov x1,#3\n1: sub x1,x1,#1\ntbnz x1,#1,1b\nadd x0,x0,#1\ntbnz x1,#0,1b",
         ("for (;;)", "continue;", "break;"), ("goto ", "do {")),
        # The early edge restarts at the header. The other paths still
        # execute the final test, including the path that skips the add.
        ("mov x1,#4\n1: sub x1,x1,#1\ntbnz x1,#1,1b\ncbz x0,2f\nadd x0,x0,#1\n2: cbnz x1,1b",
         ("for (;;)", "continue;", "break;", "local1 != 0", "output1 = local1;"), ("goto ", "block_", "do {")),
        # Physical order puts the body before the header. Both exits
        # preserve the effects between the ordinary exit and the join.
        ("mov x1,#4\nb 2f\n1: add x0,x0,#1\nsub x1,x1,#1\n2: cbnz x1,1b\nadds x0,x0,#9",
         ("while ((s.x1 != 0))",), ("goto ", "block_", "break;")),
        ("mov x1,#4\nb 2f\n1: add x0,x0,#1\nsub x1,x1,#1\ncbz x0,3f\n2: cbnz x1,1b\n3: adds x0,x0,#9",
         ("while ((s.x1 != 0))", "break;", "s.x0 == 0"), ("goto ", "block_")),
        ("mov x1,#4\nb 2f\n1: add x0,x0,#1\nsub x1,x1,#1\ncbz x0,3f\n2: cbnz x1,1b\nsub x0,x0,#5\n3: adds x0,x0,#9",
         ("for (;;)", "break;", "s.x0 - 5ull", "continue;"), ("goto ", "block_")),
        ("mov x1,#3\n1: sub x1,x1,#1\ncbz x0,2f\nadd x0,x0,#1\n2: cbnz x1,1b",
         ("do {", "if ("), ("goto ",)),
        ("mov x1,#2\n1: cbz x1,4f\nmov x0,#2\n2: cbz x0,3f\nsub x0,x0,#1\nb 2b\n3: sub x1,x1,#1\nb 1b\n4: nop",
         ("    while (",), ("goto ",)),
        # The conditional exit belongs to the outer loop. A plain break
        # would run the outer continuation and change x0.
        ("mov x1,#2\n1: cbz x1,4f\nmov x0,#2\n2: cbz x0,3f\nb.eq 4f\nsub x0,x0,#1\nb 2b\n3: sub x1,x1,#1\nadd x0,x0,#5\nb 1b\n4: nop",
         ("    while (", "if ((s.z)) return;"), ("goto ", "break;")),
        ("mov x1,#2\n1: cbz x1,4f\nmov x0,#2\n2: cbz x0,3f\nb.eq 4f\ntbz x0,#1,5f\nb.mi 4f\n5: nop\nsub x0,x0,#1\nb 2b\n3: sub x1,x1,#1\nadd x0,x0,#5\nb 1b\n4: nop\nb 6f\n6: nop",
         ("    while (", " || ", " && ", ") return;"), ("goto ", "break;")),
        ("mov x1,#2\n1: cbz x1,4f\nmov x0,#2\n2: cbz x0,3f\nb.eq 4f\nsub x0,x0,#1\nb 2b\n3: sub x1,x1,#1\nadd x0,x0,#5\nb 1b\n4: adds x0,x0,#9",
         ("[&s] {", "while (", "if ((s.z))", "}();"), ("goto ", "block_", "break;")),
        # Two distinct completion targets, local break and enclosing exit.
        ("mov x1,#2\n1: cbz x1,4f\nmov x0,#2\n2: cbz x0,3f\nb.eq 4f\nb.mi 3f\nsub x0,x0,#1\nb 2b\n3: sub x1,x1,#1\nadd x0,x0,#5\nb 1b\n4: adds x0,x0,#9",
         ("[&s] {", "break;", "if ((s.z))", "if ((s.n))", "}();"), ("goto ", "block_")),
        # A single exit may skip more than one enclosing latch.
        ("mov x1,#3\n1: cbz x1,9f\n2: tbz x1,#0,4f\n3: tbz x1,#1,5f\nb.eq 9f\nsub x1,x1,#2\nb 3b\n5: sub x1,x1,#1\nadd x0,x0,#2\nb 2b\n4: mov x1,#0\nadd x0,x0,#3\nb 1b\n9: adds x0,x0,#9",
         ("[&s] {", "        while (", "}();"), ("goto ", "block_")),
        # Independent completions with distinct side effects must not be
        # captured by a local return to the shared suffix.
        ("mov x1,#2\n1: cbz x1,4f\nmov x0,#2\n2: cbz x0,3f\nb.eq 4f\nb.mi 5f\nsub x0,x0,#1\nb 2b\n3: sub x1,x1,#1\nadd x0,x0,#5\nb 1b\n4: adds x0,x0,#9\nret\n5: sub x0,x0,#1",
         ("if (s.z) goto block_", "if (s.n) goto block_"), ("[&s]",)),
        # The early jump must execute the latch even when the latch is false.
        ("mov x1,#2\n1: sub x1,x1,#1\nb.eq 3f\nadd x0,x0,#1\nb.ne 3f\nsub x0,x0,#3\n3: cbnz x1,1b",
         ("do {", "if ("), ("goto ",)),
        ("cbz x0,1f\nadds x0,x0,#1\nb.eq 1f\nsub x0,x0,#1\n1: nop",
         ("    if (",), (" && ", "goto ")),
        # The first two tests own every entry into the third. A grouped
        # left operand can now reach the common suffix by either path.
        ("cbz x0,1f\ncbz x1,2f\n1: tbz x0,#3,2f\nadd x0,x0,#1\n2: nop",
         (" || ", " && "), ("    if (", "goto ")),
        ("b.mi 1f\nb.eq 2f\n1: cbnz x1,2f\nadd x0,x0,#7\nb 3f\n2: sub x0,x0,#9\n3: nop",
         (" || ", " && ", "} else {"), ("    if (", "goto ")),
        # Entering the final test from a different path must split the
        # expression. Neither arithmetic update may cross that boundary.
        ("b.mi 1f\nadd x0,x0,#3\ncbz x0,1f\ncbz x1,2f\n1: tbz x0,#3,2f\nsub x0,x0,#1\n2: nop",
         ("    if (", " && ", ") return;", "\n  }\n  if (!((u32(s.x0) & 8u)"), ("goto ",)),
        ("mov x1,#4\n3: cbz x0,1f\ncbz x1,2f\n1: cbz x1,2f\nadd x0,x0,#1\nsub x1,x1,#1\nb 3b\n2: nop",
         ("while (", " || ", " && "), ("goto ", "break;")),
        ("mov x1,#3\n1: cbz x1,3f\ncbz x0,2f\ntbz x0,#1,3f\n2: sub x1,x1,#1\nadd x0,x0,#1\nb 1b\n3: nop",
         ("while (", " && ", " || "), ("goto ", "break;")),
        ("mov x1,#4\n1: subs x1,x1,#1\nb.eq 3f\ncbz x0,2f\ntbz x0,#1,3f\n2: sub x0,x0,#1\nb 1b\n3: nop",
         ("for (;;)", " || ", " && ", "break;"), ("goto ",)),
        # An intervening flags write must stay inside its original path.
        ("b.eq 1f\nadds x0,x0,#1\nb.mi 2f\n1: sub x0,x0,#7\n2: nop",
         ("add_flags(", ") return;"), (" && ", " || ", "goto ")),
        ("mov x1,#3\ncbz x0,2f\n1: add x0,x0,#1\n2: sub x1,x1,#1\ncbnz x1,1b",
         ("goto block_",), ("do {",)),
        ("b 1f\n1: add x0,x0,x1", (), ("goto ", "block_")),
        ("b.eq 1f\nret\n1: add x0,x0,#1", ("if (",), ("goto ",)),
    ]
    # Enumerate the two possible taken destinations for every test
    # except the final one. Compare both layouts and dynamic behavior.
    tests = ("b.eq", "b.mi", "b.cs", "b.vs", "cbz x0,")
    for length in range(2,len(tests)+1):
        for mask in range(1 << (length-1)):
            chain = [f"{test} {1 if mask & (1<<i) else 2}f"
                     for i,test in enumerate(tests[:length])]
            operators = ((" || ",) if mask else ()) + ((" && ",) if mask!=(1<<(length-1))-1 else ())
            for alternative in (False,True):
                tail = ["1: add x0,x0,#17"]
                if alternative:
                    tail.extend(("b 3f","2: sub x0,x0,#9","3: nop"))
                else:
                    tail.append("2: nop")
                required = ("if (",)+operators+(("} else {",) if alternative else ())
                layouts.append(("\n".join(chain+tail), required, ("goto ", "block_", "    if (")))
    forms.extend(["mrs x0,nzcv", "mrs xzr,nzcv", "msr nzcv,x0", "msr nzcv,xzr",
                  "msr nzcv,x1\nmrs x0,nzcv", "mrs x0,nzcv\nmsr nzcv,x0",
                  "msr nzcv,x0\nadc x0,x1,xzr", "cmp x1,x0\nmrs x0,nzcv",
                  "msr nzcv,x1\ncsel x0,x0,x1,ge"])
    # Compare aliases discard their result. Arithmetic forms overwrite the
    # old right operand only after computing both result and NZCV.
    for sp,reg in (("wsp","w"),("sp","x")):
        operands = ["#0","#4095","#4095,lsl #12",reg+"zr"]
        for ext in ("uxtb","uxth","uxtw","uxtx","sxtb","sxth","sxtw","sxtx"):
            source = "x" if ext.endswith("x") and sp=="sp" else "w"
            operands.extend(f"{source}0,{ext} #{shift}" for shift in (0,4))
        for rhs in operands:
            for mnemonic in ("cmp","cmn"):
                forms.append(f"{mnemonic} {sp},{rhs}")
            for mnemonic in ("adds","subs","add","sub"):
                forms.append(f"{mnemonic} {reg}0,{sp},{rhs}")
        forms.append(f"cmp {sp},#0\ncsel {reg}0,{reg}1,{reg}0,hi")
    # Live intermediates become width-specific locals, preserving the
    # final architectural state even when both operands alias a destination.
    layouts.extend([
        ("add w0,w0,w1\nadd x0,x0,x0",
         ("const u32 value1 = input0 + input1;", "return u64(value1) + u64(value1);"), ("s.x0 = u32(",)),
        ("add x1,x0,x1\neor w0,w1,w0\nsub x1,x1,x0",
         ("const u64 value1 = input0 + input1;", "u32(value1)",
          "const u64 value3 = value1 - u64(value2);", "output1 = value3;",
          "return value2;", "s.x0 = compute_"), ("s.x1 =", "scalar_")),
        ("add x0,x0,#1\neor x0,x0,x1\nsub w0,w0,#1",
         ("const u64 value1 = ", "const u64 value2 = value1 ^ u64(input1);", "u32(value2)"), ()),
        ("add x0,x0,#1\nadds x0,x0,x1", ("add_flags(",), ("const u64 value",)),
        ("add x0,x0,#1\ncbz x1,1f\nsub x0,x0,#2\n1: nop", ("result = ",), ("const u64 value",)),
        ("add x0,x0,#1\nmov x0,#5", ("s.x0 = ",), ("const u64 value",)),
    ])
    # Predicate consumers share the joined value. An exposed entry or
    # return must still keep its complete architectural definition.
    layouts.extend([
        ("cbz x1,1f\nadd x0,x0,#5\nb 2f\n1: sub x0,x0,#3\n2: eor x0,x0,x1",
         ("u64 value2;", "value2 = result + ", "value2 = result - ", "result = value2 ^ input1;"),
         ("const u64 value",)),
        ("cbz x1,1f\nsub w0,w0,#1\nb 2f\n1: add x0,x0,#9\n2: add x0,x0,x0",
         ("u64 value4;", "value4 = u32(", "result = value4 + value4;"), ()),
        ("cbz x1,1f\nadd w0,w0,#5\nb 2f\n1: sub w0,w0,#3\n2: eor x0,x0,x1",
         ("u32 value2;", "result = u64(value2) ^ input1;"), ()),
        ("cbz x1,1f\nadd x0,x0,#5\n1: eor x0,x0,x1",
         ("result = result ^ input1;",), ("u64 value",)),
        ("add x0,x0,#1\ncbz x0,1f\nsub x0,x0,#1\n1: eor x0,x0,x1",
         ("value1 = result + 1ull;", "value1 == 0", "result = value1 ^ input1;"),
         ("if (!(result == 0))",)),
        # A predicate can be the only use. Both arms overwrite the result.
        ("add w0,w1,#1\ncbz x0,1f\nmov w0,#7\nret\n1: mov w0,#9",
         ("const u32 value1 = input1 + 1u;", "u64(value1) == 0", "return result;"), ("input0",)),
        ("add x0,x1,#1\ntbz x0,#7,1f\nmov x0,#3\nret\n1: mov x0,#4",
         ("const u64 value1 = ", "u32(value1) & 128u"), ("input0",)),
        # An exit that returns the tested value pins its entire web.
        ("add x0,x1,#1\ncbnz x0,1f\nmov x0,#3\n1: nop",
         ("result = input1 + ", "result != 0", "return result;"), ("u64 value",)),
        # The entry jumps past a shared continuation to a physically
        # later dominator. The jump back to the outer test is acyclic.
        ("b 3f\n0: cbz x1,1f\nadd x0,x0,#1\ncbz x0,2f\nadd x0,x0,#2\nb 2f\n"
         "1: sub x0,x0,#3\n2: b 4f\n3: b 0b\n4: add x0,x0,#4",
         ("if (", "} else {", "+ 4ull;"), ("goto ", "block_", "while (")),
        # A local leave exits the enclosing loop, then executes the suffix.
        ("and x0,x0,#7\n1: cbz x0,4f\n2: tbz x0,#0,3f\ncbz x1,4f\nsub x0,x0,#1\nb 2b\n3: cbz x0,4f\nsub x0,x0,#1\nb 1b\n4: add x0,x0,#9",
         ("[&] {", "return;", "}();", "return result;"), ("goto ", "block_")),
        ("add x0,x0,#1\ncbz x1,1f\nsub x0,x0,#1\n1: nop",
         ("result = result + ",), ("u64 value",)),
        ("mov x1,#3\nadd x0,x0,#1\n1: eor x0,x0,x1\nsub x1,x1,#1\ncbnz x1,1b\nadd x0,x0,#2",
         ("u64 result", "u64 value2;", "do {", "value2 = value2 ^ local1;", "} while (",
          "result = value2 + 2ull;", "output1 = local1;", "return result;"), ("goto ",)),
    ])
    layouts.extend([
        ("add w0,w0,w1\neor x0,x0,x1",
         ("(u32 input0, u64 input1)", "input0 + u32(input1);",
          "return u64(value1) ^ input1;"), ()),
        ("add x0,x0,x1\neor w0,w0,w1",
         ("u32 scalar_", "(u32 input0, u32 input1)",
          "return u32(value1) ^ input1;"), ()),
        ("mov w0,#42", ("u32 scalar_", "return 42u;"), ("input0",)),
        ("add x0,x1,#1", ("(u64 input1)", "return input1 + 1ull;"), ("input0",)),
    ])
    layouts.extend([
        ("add x0,x0,#1\ncbz x0,1f\nmov w0,#8\nb 2f\n1: mov w0,#6\n2: nop",
         ("u32 scalar_", "(u64 input0)", "u64 result = input0;"), ()),
        # An untouched exit returns the entire entry value, including high bits.
        ("cbz w1,1f\nmov w0,#9\n1: nop",
         ("(u64 input0, u32 input1)", "u64 result = input0;", "return result;"), ()),
        # Neither arm reads the entry result. The condition reads only W1.
        ("cbz w1,1f\nmov w0,#11\nb 2f\n1: mov w0,#7\n2: nop",
         ("u32 scalar_", "(u32 input1)", "u32 result;"), ("input0",)),
        ("and x0,x0,#7\n1: cbz x0,2f\nsub x0,x0,#1\nb 1b\n2: nop",
         ("u64 result = input0;", "while (", "return result;"), ("goto ",)),
        ("cbnz x1,1f\nmov x0,#2\nret\n1: mov x0,#4",
         ("(u64 input1)", "return result;"), ("input0",)),
    ])
    # Logical inputs include old destinations and accumulators. Check
    # definition identity as well as the independently executed results.
    layouts.extend([
        ("movz x0,#7\nmovk x0,#3,lsl #48\nbfi x0,x1,#9,#8",
         ("const u64 value1", "value1 & ~", "value2 & ~", "(u32 input1)"),
         ("input0",)),
        ("add w0,w0,#1\nmsub x0,x1,x1,x0",
         ("const u32 value1", "return u64(value1) - input1 * input1;"), ()),
        ("add x0,x0,#1\nextr x0,x1,x0,#0",
         ("return value1;",), ("input1",)),
        ("cbz w1,1f\nmov w0,#5\nb 2f\n1: mov x0,#7\n2: madd x0,x1,x1,x0",
         ("u64 value4;", "result = value4 + input1 * input1;"), ("input0",)),
        ("cbz w1,1f\nmov w0,#5\nb 2f\n1: mov x0,#7\n2: bfi x0,x1,#4,#8",
         ("u64 value4;", "result = (value4 & ~", "(u32 input1)"), ("input0",)),
        ("cbz w1,1f\nmovk x0,#1\nb 2f\n1: smaddl x0,w1,w1,x0\n2: nop",
         ("(u64 input0, u32 input1)", "u64 result = input0;", "result & ~"), ()),
        ("and x0,x0,#7\n1: sub x0,x0,#1\nubfx x0,x0,#0,#3\ncbnz x0,1b",
         ("u64 result = input0;", "return result;"), ()),
    ])
    layouts.extend([
        ("smaddl x0,w0,w1,x0",
         ("return input0 + u64(int(input0)) * u64(int(input1));",), (" ^ ",)),
        ("add w0,w0,#1\nsmsubl x0,w0,w1,x1",
         ("u64(int(value1)) * u64(int(input1))",), (" ^ ",)),
        ("add x0,x0,w1,sxth #4", ("u64(short(input1)) << 4",), (" ^ ",)),
        ("sbfiz x0,x1,#4,#8", ("static_cast<signed char>", "<< 4"), (" ^ ",)),
        ("sbfx x0,x1,#7,#13", (" ^ 4096ull", " - 4096ull"), ("short(",)),
    ])
    decisions = ["b", *(f"b.{cc}" for cc in
                  "eq ne cs cc mi pl vs vc hi ls ge lt gt le".split())]
    for op in ("cbz", "cbnz"):
        decisions.extend(f"{op} {reg}0," for reg in ("w", "x"))
    for op in ("tbz", "tbnz"):
        decisions.extend(f"{op} x0,#{bit}," for bit in (0, 31, 32, 63))
    first_decision = len(forms)
    forms.extend(f"{op} 1f\nmov x0,#0\nret\n1: mov x0,#1" for op in decisions)
    layouts.extend([
        ("rbit w0,w1\nnop\nudiv x0,x0,x1\nnop",
         ("const u32 value1 = reverse_bits(u32(input1));",
          "return input1 == 0 ? 0ull : u64(value1) / input1;"), ("input0",)),
        ("clz x0,x0\nsdiv x0,x0,x1\nsmulh x0,x1,x0",
         ("const u64 value1 = clz(input0);", "sdiv_wrap_zero(value1, input1)",
          "return signed_multiply_high(input1, value2);"), ()),
        ("clz w0,w0\nadd x0,x0,x1\ncmp x0,x1\nrev x0,x0\nsub x0,x0,x1",
         ("const u32 value1", "s.x0 = u64(value1) + s.x1;",
          "const u64 value4 = byteswap(s.x0);", "s.x0 = value4 - s.x1;"),
         ("scalar_", "value2", "value3")),
        ("cbz x1,1f\nclz w0,w1\nb 2f\n1: rev x0,x1\n2: umulh x0,x0,x1",
         ("unsigned_multiply_high(", "(u64 input1)"), ("input0",)),
    ])
    # Distinguish upper bits carried through arithmetic from those observed
    # by control, right shifts, division and a live path around an overwrite.
    widths = {
        # A syntactic read with no observed bits is not an argument.
        "add x0,x0,x1,lsl #32\nmov w0,w0": ([(0,32)],32),
        "add x0,x0,x1,lsl #31\nmov w0,w0": ([(0,32),(1,32)],32),
        "add x0,x0,x9,lsl #32\nmov w0,w0": ([(0,32)],32),
        "lsl x0,x1,#32\nand x0,x0,#0xffff": ([],64),
        "lsl x0,x0,#32\nmov w0,w0": ([],32),
        "cbz w1,1f\nlsl x0,x0,#32\nb 2f\n1: mov w0,#9\n2: mov w0,w0": ([(1,32)],32),
        "cbz w1,1f\nlsl x0,x0,#32\nb 2f\n1: mov w0,#9\n2: nop": ([(0,32),(1,32)],64),
        "lsl x0,x1,#32\ntbz x0,#31,1f\nmov w0,#7\nret\n1: mov w0,#1": ([],32),
        "lsl x0,x1,#32\ntbz x0,#32,1f\nmov w0,#7\nret\n1: mov w0,#1": ([(1,32)],32),
        # The high half can die in separate fields, including after a join.
        "movk x0,#2,lsl #32\nmovk x0,#3,lsl #48": ([(0,32)],64),
        "movk x0,#2,lsl #32\nmovk x0,#3,lsl #16": ([(0,64)],64),
        "bfi x0,x1,#32,#32": ([(0,32),(1,32)],64),
        "bfi x0,x1,#32,#31": ([(0,64),(1,32)],64),
        "lsr x0,x1,#16\nand x0,x0,#0xffff": ([(1,32)],64),
        "lsr x0,x1,#16\nand x0,x0,#0x1ffff": ([(1,64)],64),
        "rev x0,x1\nlsr x0,x0,#32": ([(1,32)],64),
        "rbit x0,x1\nlsr x0,x0,#31": ([(1,64)],64),
        "asr x0,x1,#31\nand x0,x0,#1": ([(1,32)],64),
        "asr x0,x1,#31\nlsr x0,x0,#63": ([(1,64)],64),
        "eor x0,x0,x1,ror #8\nand x0,x0,#0xffffff": ([(0,32),(1,32)],64),
        "add x0,x0,x1,asr #8\nand x0,x0,#0x1ffffff": ([(0,32),(1,64)],64),
        "ubfx x0,x1,#16,#32\ntbz x0,#15,1f\nmov w0,#7\nret\n1: mov w0,#1": ([(1,32)],32),
        "ubfx x0,x1,#16,#32\ntbz x0,#16,1f\nmov w0,#7\nret\n1: mov w0,#1": ([(1,64)],32),
        "cbz w1,1f\nmovk x0,#1,lsl #48\nb 2f\n1: movk x0,#3,lsl #48\n2: movk x0,#4,lsl #32": ([(0,32),(1,32)],64),
        "cbz w1,1f\nmovk x0,#1,lsl #48\nb 2f\n1: movk x0,#3,lsl #16\n2: movk x0,#4,lsl #32": ([(0,64),(1,32)],64),
        "1: lsr x0,x0,#1\ntbnz x0,#0,1b\nand x0,x0,#1": ([(0,64)],64),
        "1: lsl x0,x0,#1\ntbnz x0,#31,1b\nand x0,x0,#1": ([(0,32)],64),
        "mov w0,#1\n1: tbz x0,#0,2f\nand x0,x1,#-2\nb 1b\n2: nop": ([(1,64)],64),
        "mov w0,#1\n1: tbz x0,#0,2f\nand x0,x1,#-2\nb 1b\n2: mov w0,w0": ([(1,32)],32),
        "mul x0,x0,x1\nrev16 x0,x0\nadd w0,w0,#1": ([(0,32),(1,32)],32),
        "add x0,x0,x1,lsr #32\nadd w0,w0,#1": ([(0,32),(1,64)],32),
        "eor x0,x0,x1,ror #3\nadd w0,w0,#1": ([(0,32),(1,64)],32),
        "udiv x0,x0,x1\nmov w0,w0": ([(0,64),(1,64)],32),
        "extr x0,x0,x1,#33\nadd w0,w0,#1": ([(0,32),(1,64)],32),
        "add x0,x0,x1\ntbz x0,#63,1f\nmov w0,#0\nret\n1: mov w0,#1": ([(0,64),(1,64)],32),
        "cbz w1,1f\nadd x0,x0,x1\nb 2f\n1: sub x0,x0,x1\n2: mov w0,w0": ([(0,32),(1,32)],32),
        "cbz w1,1f\nadd x0,x0,x1\nb 2f\n1: sub x0,x0,x1\n2: lsr x0,x0,#32": ([(0,64),(1,64)],64),
        "and x0,x0,#3\n1: cbz w0,2f\nsub x0,x0,#1\nadd x0,x0,x1,lsl #32\nb 1b\n2: nop": ([(0,32),(1,32)],64),
        "and x0,x0,#3\n1: cbz w0,2f\nsub x0,x0,#1\neor x0,x0,x1,lsl #32\nb 1b\n2: mov w0,w0": ([(0,32)],32),
    }
    # A dead computation must not invent a parameter. Both the branch
    # predicate and a value returned along just one path remain live.
    unused = {
        "add x0,x9,x1\nmov w0,#7": ([],32),
        "add x0,x9,x1\nmadd x0,x0,x1,x0\nmov x0,#5": ([],64),
        "csel x0,x9,x1,hi\nmov w0,#7": ([],32),
        "add x0,x1,#1\nmov x0,x9\nmov w0,w1": ([(1,32)],32),
        "cbz w1,1f\nadd x0,x9,x1\nb 2f\n1: sub x0,x9,x1\n2: mov w0,#7": ([],32),
        "add x0,x9,x1\ncbz w1,1f\nmov w0,#7\nret\n1: mov w0,#8": ([(1,32)],32),
        "add x0,x1,#1\ncbz w1,1f\nmov w0,#7\n1: nop": ([(1,64)],64),
        "add x0,x1,#1\ncbz w0,1f\nmov w0,#7\nret\n1: mov w0,#8": ([(1,32)],32),
    }
    # A private wide predicate has independent storage from the returned word.
    narrow_result = "add x0,x1,#1\ntbz x0,#63,1f\nmov w0,#7\nret\n1: mov w0,#8"
    layouts.append((narrow_result, ("u32 result;", "const u64 value1 = input1 + 1ull;"),
                    ("u64 result",)))
    for op in ("csel", "csinc", "csinv", "csneg", "adc", "sbc"):
        suffix = ",ne" if op.startswith("cs") else ""
        body = f"cbz w1,1f\n{op} x0,x9,x1{suffix}\n1: mov w0,#8"
        unused[body] = ([],32)
    widths.update(unused)
    # A discarded result is transparent even when it reads a flag or
    # a register outside the argument bank. Its PC can still be a target.
    for discard in ("adc xzr,x9,x1", "csel wzr,w1,w9,ne", "smulh xzr,x0,x1",
                    "eor wzr,w0,w1", "udiv xzr,x1,x0", "movz xzr,#4"):
        widths[f"mov x0,x9\n{discard}\nmov w0,#5"] = ([],32)
        widths[f"cbz w1,1f\nadd x0,x0,#7\n1: {discard}\nadd x0,x0,#1"] = ([(0,64),(1,32)],64)
    widths["and x0,x0,#7\n1: adc xzr,x0,x1\ncbz x0,2f\nsub x0,x0,#1\nb 1b\n2: nop"] = ([(0,32)],64)
    visible_flags = [f"mov w0,#5\n{op} xzr,x0,x1" for op in ("adds", "adcs", "ands")]
    forms.extend(visible_flags)
    widths.update({
        "mov x0,x0": ([(0,64)],64),
        "mov w0,w0": ([(0,32)],32),
        "mov x1,x1\nadd x0,x0,#2": ([(0,64)],64),
        "mov w0,#5\nsub x0,x0,#0": ([],32),
        "cbz w1,1f\nmov x0,x0\n1: nop": ([(0,64),(1,32)],64),
        "cbz w1,1f\nadd x1,x1,#0\n1: mov w0,#9": ([],32),
        "and x0,x0,#7\n1: mov x1,x1\ncbz x0,2f\nsub x0,x0,#1\nb 1b\n2: nop":
            ([(0,32)],64),
    })
    forms.extend(["mov w1,w1\nmov w0,#7", "mov x1,x1", "nop", "eor xzr,x0,x1"])
    for tail in ("mov x0,#7", "add x0,x0,#7"):
        dead = tail.startswith("mov")
        body = ("mov x1,#3\n1: add x0,x0,#19\nsub x1,x1,#1\ncbnz x1,1b\n" + tail)
        layouts.append((body, () if dead else ("19ull",), ("19ull",) if dead else ()))
    # A flag read is evaluated in place. It can consume and define a
    # private local, but its flags are absent from a scalar signature.
    flag_layout = len(layouts)
    for op in ("csel", "csinc", "csinv", "csneg", "adc", "sbc"):
        suffix = ",hi" if op.startswith("cs") else ""
        condition = "s.c && !s.z" if suffix else " + s.c"
        for reg in ("w", "x"):
            body = f"add {reg}0,{reg}0,{reg}1\n{op} {reg}0,{reg}0,{reg}1{suffix}\neor x0,x0,x1"
            layouts.append((body, ("value1", "value2", condition), ("scalar_",)))
        joined = f"cbz x1,1f\nadd w0,w0,#1\nb 2f\n1: sub x0,x0,#1\n2: {op} x0,x1,x0{suffix}\neor x0,x0,x1"
        layouts.append((joined, ("value4", "value5", condition), ("scalar_",)))
    layouts.extend([
        ("add x0,x0,x1\nadcs x0,x0,x1\nsub x0,x0,x1",
         ("add_carry_flags(",), ("value1", "value2", "scalar_")),
        ("sub x0,x0,x1\nsbcs x0,x0,x1\nadd x0,x0,x1",
         ("add_carry_flags(",), ("value1", "value2", "scalar_")),
    ])
    # The unselected operand can lie outside the ABI argument bank.
    widths.update({
        "csneg x0,x1,x9,nv": ([(1,64)],64),
        "csinv w0,w1,w9,al": ([(1,32)],32),
        "csel x0,x1,x1,lt": ([(1,64)],64),
        "csel w0,wzr,wzr,eq": ([],32),
        "cbz x1,1f\ncsinc x0,x1,x9,nv\nb 2f\n1: csel w0,w1,w1,lt\n2: add x0,x0,#1":
            ([(1,64)],64),
    })
    # Identity inputs vanish before signature inference. A nonzero shift
    # on the same register, a live flag write and the accumulator survive.
    for reg, bits in (("w", 32), ("x", 64)):
        dst, src, zero = reg+"0", reg+"1", reg+"zr"
        for op in ("eor", "bic", "sub", "eon", "orn"):
            widths[f"{op} {dst},{src},{src}"] = ([],bits)
            widths[f"{op} {dst},{src},{src},lsl #1"] = ([(1,bits)],bits)
        for op in ("sdiv", "udiv"):
            for lhs,rhs in ((src,zero),(zero,src)):
                widths[f"{op} {dst},{lhs},{rhs}"] = ([],bits)
        for op in ("lslv", "lsrv", "asrv", "rorv"):
            widths[f"{op} {dst},{zero},{src}"] = ([],bits)
            widths[f"{op} {dst},{src},{zero}"] = ([(1,bits)],bits)
        for op in ("madd", "msub"):
            widths[f"{op} {dst},{zero},{dst},{src}"] = ([(1,bits)],bits)
        for op in ("and", "bic", "orn"):
            widths[f"{op} {dst},{src},{zero},ror #7"] = ([],bits) if op != "bic" else ([(1,bits)],bits)
        for op in ("and", "orr"):
            widths[f"{op} {dst},{src},{src}"] = ([(1,bits)],bits)
    for op in ("smaddl", "smsubl", "umaddl", "umsubl"):
        widths[f"{op} x0,w9,wzr,x1"] = ([(1,64)],64)
    widths.update({
        "sub x0,x9,x9,sxtx": ([],64),
        "sub w0,w9,w9,uxtw": ([],32),
        "sub x0,x1,w1,sxtw": ([(1,64)],64),
        "sub x0,x1,x1,uxtx #1": ([(1,64)],64),
        "add x0,x1,wzr,sxtb #3": ([(1,64)],64),
        "bfxil x0,x0,#1,#8": ([(0,64)],64),
        "bfxil w0,w0,#0,#8": ([(0,32)],32),
        "bfi x0,xzr,#7,#8": ([(0,64)],64),
        # Counts fit in a bounded result. CLZ includes the word width,
        # whereas CLS excludes the sign bit even for all-zero input.
        "clz x0,x9\nlsr x0,x0,#7": ([],64),
        "clz x0,x1\nlsr x0,x0,#6": ([(1,64)],64),
        "cls x0,x9\nlsr x0,x0,#6": ([],64),
        "cls x0,x1\nlsr x0,x0,#5": ([(1,64)],64),
        "clz w0,w9\nlsr w0,w0,#6": ([],32),
        "clz w0,w1\nlsr w0,w0,#5": ([(1,32)],32),
        "cls w0,w9\nlsr w0,w0,#5": ([],32),
        "clz x0,x9\ntbz x0,#7,1f\nmov w0,#1\nret\n1: mov w0,#2": ([],32),
        "clz x0,x1\ntbz x0,#6,1f\nmov w0,#1\nret\n1: mov w0,#2": ([(1,64)],32),
        "cbz w1,1f\nclz x0,x0\nb 2f\n1: cls x0,x0\n2: lsr x0,x0,#7": ([(1,32)],64),
        "cbz w1,1f\nclz x0,x0\nb 2f\n1: cls x0,x0\n2: lsr x0,x0,#6": ([(0,64),(1,32)],64),
        "ubfx x0,x9,#16,#8\nlsrv x0,x0,x1\nlsr x0,x0,#8": ([],64),
        "ubfx x0,x9,#16,#8\nasrv x0,x0,x1\nlsr x0,x0,#8": ([],64),
        "ubfx x0,x0,#16,#8\nrorv x0,x0,x1\nlsr x0,x0,#8": ([(0,32),(1,32)],64),
        "ubfx x0,x0,#16,#8\nlsrv x0,x0,x1\nlsr x0,x0,#7": ([(0,32),(1,32)],64),
        "sbfx x0,x0,#32,#8\nasrv x0,x0,x1\nlsr x0,x0,#63": ([(0,64),(1,32)],64),
    })
    forms.extend(["subs x0,x1,x1", "ands w0,wzr,w1,lsr #7", "bics x0,x1,x1",
                  "subs x0,x1,x1,sxtx", "bfxil x0,x0,#0,#8"])
    # Variable shift counts are conditional on a possible data bit. The
    # same count can also be observed independently on another path.
    widths.update({
        "ubfx x0,x1,#16,#8\nlsrv x0,x0,x9\nlsr x0,x0,#8": ([],64),
        "and x0,x1,#255\nlsrv x0,x0,x9\nlsrv x0,x0,x1\nlsr x0,x0,#8": ([],64),
        "lsl w0,w0,#16\nlslv w0,w0,w9\nand w0,w0,#65535": ([],32),
        "lsl w0,w0,#15\nlslv w0,w0,w1\nand w0,w0,#65535": ([(0,32),(1,32)],32),
        "mov x0,#256\nlsrv x0,x0,x1\nlsr x0,x0,#8": ([(1,32)],64),
        "mov x0,#1\nlslv x0,x0,x1": ([(1,32)],64),
        "mov x0,#0\nrorv x0,x0,x9": ([],64),
        "orr x0,x0,#256\nlsrv x0,x0,x1\nlsr x0,x0,#8": ([(0,64),(1,32)],64),
        "and x0,x0,#255\norr x0,x0,#256\nlsrv x0,x0,x1\nlsr x0,x0,#8": ([(1,32)],64),
        "and x0,x0,#255\nasrv x0,x0,x1\nlsr x0,x0,#8\nadd x0,x0,x1": ([(1,64)],64),
        "cbz w1,1f\nubfx x0,x0,#16,#8\nlsrv x0,x0,x9\nlsr x0,x0,#8\nret\n1: mov x0,#2": ([(1,32)],64),
        "cbz w0,1f\nmov x0,#0\nb 2f\n1: mov x0,#1\n2: lslv x0,x0,x1": ([(0,32),(1,32)],64),
        "cbz w0,1f\nmov x0,#0\nlslv x0,x0,x1\nret\n1: mov x0,x1": ([(0,32),(1,64)],64),
    })
    # At joins every incoming definition must exclude the observed bit.
    # Retain the count if either arm can set it, irrespective of arm order.
    for left,right in ((256,8),(8,256),(256,256)):
        body = (f"cbz w0,1f\nmov x0,#{left}\nb 2f\n1: mov x0,#{right}\n"
                "2: lsrv x0,x0,x1\nlsr x0,x0,#8")
        widths[body] = ([(0,32),(1,32)],64)
    widths.update({
        "and x0,x0,#255\ncbz w1,1f\nlsrv x0,x0,x9\n1: lsr x0,x0,#8": ([(1,32)],64),
        "mov x0,#0\n1: lsrv x0,x0,x9\ncbnz x0,1b": ([],64),
        "mov x0,#7\n1: sub x0,x0,#1\ncbnz x0,1b\nand x0,x0,#255\nb 2f\n2: lsrv x0,x0,x9\nlsr x0,x0,#8":
            ([],64),
        "1: lsrv x0,x0,x1\nlsr x0,x0,#1\ncbnz x0,1b": ([(0,64),(1,32)],64),
        "mov x0,#8\n1: lsrv x0,x0,x1\nlsr x0,x0,#1\ntbnz x0,#2,1b": ([(1,32)],64),
        "cbz w0,1f\nmov x0,#0\nb 2f\n1: mov x0,x1\n2: lslv x0,x0,x1": ([(0,32),(1,64)],64),
    })
    # Constant returns use the same logical operands as the local bindings,
    # including read-modify-write, implicit zeros and the third accumulator.
    constants = {
        "and x0,x1,#255\nlsrv x0,x0,x9\nlsrv x0,x0,x1\nlsr x0,x0,#8": "0ull",
        "lsl w0,w0,#16\nlslv w0,w0,w9\nand w0,w0,#65535": "0u",
        "clz x0,x9\nlsr x0,x0,#7": "0ull",
        "cls w0,w9\nlsr w0,w0,#5": "0u",
        "cbz w0,1f\nmov x0,#255\nb 2f\n1: mov x0,#8\n2: lsrv x0,x0,x1\nlsr x0,x0,#8": "0ull",
        "cbz w1,1f\nmov x0,#255\nb 2f\n1: mov x0,#8\n2: lsrv x0,x0,x9\nlsr x0,x0,#8": "0ull",
        "mov x0,#3\nmadd x0,x0,x0,x0": "12ull",
        "mov w0,#1\nmovk w0,#2,lsl #16": "131073u",
        "mov x0,#-1\nbfi x0,xzr,#0,#8": "18446744073709551360ull",
        "mov x0,#-1\nadd w0,w0,#2": "1u",
        "mov x0,#5\nextr x0,x9,x0,#0": "5ull",
        "mov x0,#3\nmsub x0,x0,x0,xzr": "18446744073709551607ull",
    }
    for body,value in constants.items():
        widths[body] = ([],64 if value.endswith("ull") else 32)
    first_layout = len(forms)
    forms.extend(body for body,_,_ in layouts)
    forms.extend(widths)
    conditional_aliases = [f"{op} {reg}0,{reg}1,{reg}1,ne"
                           for op in ("csinc", "csinv", "csneg") for reg in ("x", "w")]
    forms.extend(conditional_aliases)
    base_count = len(forms)
    for reg in ("w", "x"):
        for op in ("abs", "ctz", "cnt"):
            forms.append(f"{op} {reg}0,{reg}1")
        for op in ("smax", "smin", "umax", "umin"):
            forms.append(f"{op} {reg}0,{reg}0,{reg}1")
            for imm in ((-128, -1, 0, 127) if op[0]=="s" else (0, 127, 128, 255)):
                forms.append(f"{op} {reg}0,{reg}1,#{imm}")
    folded_cssc = {}
    for reg,bits in (("w",32), ("x",64)):
        for op in ("smin","smax","umin","umax"):
            folded_cssc[f"{op} {reg}0,{reg}1,{reg}1"] = ([(1,bits)],bits)
        for rhs in ("#0",reg+"zr"):
            folded_cssc[f"umin {reg}0,{reg}9,{rhs}"] = ([],bits)
            folded_cssc[f"umax {reg}0,{reg}1,{rhs}"] = ([(1,bits)],bits)
        folded_cssc[f"umin {reg}0,{reg}zr,{reg}9"] = ([],bits)
        folded_cssc[f"umax {reg}0,{reg}zr,#255"] = ([],bits)
        forms.extend([f"smin {reg}0,{reg}1,{reg}zr",f"smax {reg}0,{reg}1,{reg}zr"])
    forms.extend(body for body in folded_cssc if body not in forms)
    widths.update(folded_cssc)
    bounded = {
        "cnt x0,x9\nand x0,x0,#128": ([],64),
        "cnt x0,x1\nand x0,x0,#64": ([(1,64)],64),
        "ctz x0,x9\nlsr x0,x0,#7": ([],64),
        "ctz x0,x1\nlsr x0,x0,#6": ([(1,64)],64),
        "umin x0,x9,#128\nlsr x0,x0,#8": ([],64),
        "umin x0,x1,#128\nand x0,x0,#1": ([(1,64)],64),
        "umin x0,x1,#128\nlsr x0,x0,#7": ([(1,64)],64),
        "smin x0,x1,#127\nlsr x0,x0,#8": ([(1,64)],64),
        "abs x0,x1\nand x0,x0,#1": ([(1,32)],64),
        "abs x0,x1\nand x0,x0,#2": ([(1,64)],64),
    }
    forms.extend(bounded)
    widths.update(bounded)
    # Either operand can determine a min/max result. Adjacent bounds
    # still need the argument, as do W definitions consumed by wider X ops.
    for reg,bits,suffix in (("w",32,"u"),("x",64,"ull")):
        sign = 1 << (bits - 1)
        for op,limit in (("umin",0),("umax",2*sign-1),("smin",sign),("smax",sign-1)):
            for a,b in ((0,1),(1,0)):
                body = f"mov {reg}0,#{limit}\n{op} {reg}0,{reg}{a},{reg}{b}"
                forms.append(body)
                constants[body] = f"{limit}{suffix}"
                widths[body] = ([],bits)
            near = limit + (1 if op.endswith("min") else -1)
            body = f"mov {reg}0,#{near}\n{op} {reg}0,{reg}1,{reg}0"
            forms.append(body)
            widths[body] = ([(1,bits)],bits)
    body = "mov w0,#-1\numax x0,x0,x1"
    forms.append(body)
    widths[body] = ([(1,64)],64)
    body = "cbz w1,1f\nmov x0,#-1\nb 2f\n1: mov x0,#-1\n2: umax x0,x0,x1"
    forms.append(body)
    constants[body] = "18446744073709551615ull"
    widths[body] = ([],64)
    flag_start = len(forms)
    forms.extend(["cfinv", "cfinv\nadc x0,x0,x1", "setf8 w0", "setf16 w1",
                  "setf8 wzr", "setf16 wzr", "rmif xzr,#63,#15",
                  "setf8 w0\nb.vc 1f\nadd x0,x0,#1\n1: nop"])
    for mask in range(16):
        for rotate in (0,1,31,60,63):
            forms.append(f"rmif x0,#{rotate},#{mask}")
    flag2_start = len(forms)
    forms.extend(["axflag", "xaflag", "axflag\nxaflag", "xaflag\naxflag",
                  "xaflag\ncsel x0,x0,x1,mi", "axflag\nadc x0,x1,x0"])
    crc_start = len(forms)
    for variant in ("crc32", "crc32c"):
        for suffix in "bhwx":
            source = "x" if suffix == "x" else "w"
            for dest, seed, data_reg in (("w0","w0","1"), ("w0","w1","0"),
                                         ("w0","wzr","0"), ("w0","w0","zr"),
                                         ("wzr","w1","0")):
                forms.append(f"{variant}{suffix} {dest},{seed},{source}{data_reg}")
    forms.extend(["add w0,w0,w1\ncrc32cx w0,w1,x0",
                  "rev x0,x0\ncrc32x w0,w0,x0",
                  "cbz w1,1f\ncrc32cx w0,w1,x0\nb 2f\n1: mov w0,#1\n2: nop"])
    data = [(0x8000000000000000, 0xffffffffffffffff), (0x80000000, 0xffffffff), (0x7fffffff, 1), (0x7fffffffffffffff, 1), (0xffffffffffffffff, 0),
            (0x8000000000000000, 1), (0x80000000, 1), (0, 0), (1, 0xffffffffffffffff), (0x7fffffff, 0x80000000),
            (0x8000000000000000, 0x7fffffffffffffff),
            (0, 0x7fffffff), (1, 0x8000000000000000),
            (0x0123456789abcdef, 0xfedcba9876543210)]
    hbc_start = len(forms)
    conditions = "eq ne cs cc mi pl vs vc hi ls ge lt gt le al nv".split()
    forms.extend(f"bc.{cc} 1f\nmov x0,#0\nret\n1: mov x0,#1" for cc in conditions)
    mte_start = len(forms)
    for op in ("subp", "subps"):
        for lhs, rhs in (("x0","x1"), ("x1","x0"), ("sp","x1"), ("x0","sp"), ("sp","sp")):
            for dst in ("x0", "xzr"):
                forms.append(f"{op} {dst},{lhs},{rhs}")
        # Equal low 56 bits under distinct tags, then opposite sides of bit 55.
        forms.extend([f"mov x0,#0x1200000000000000\nmov x1,#0xee00000000000000\n{op} x0,x0,x1",
                      f"mov x0,#0x80000000000000\nmov x1,#0x7fffffffffffff\n{op} x0,x0,x1"])
    forms.extend(["cmpp x0,x1", "cmpp sp,x1", "cmpp x0,sp", "subps x0,x1,x1"])
    for body in ("subp x0,x1,x1", "cbz w1,1f\nsubp x0,x0,x0\nret\n1: subp x0,x1,x1"):
        forms.append(body)
        widths[body] = ([],64)
        constants[body] = "0ull"
    for addr in ("x0","x1","sp"):
        for mask in ("x0","x1","xzr"):
            for dst in ("x0","x1","xzr"):
                forms.append(f"gmi {dst},{addr},{mask}")
    for tag in range(16):
        forms.append(f"movz x0,#{(0xf0 | tag) << 8},lsl #48\ngmi x0,x0,x1")
    forms.append("gmi x0,x0,x1\nand x0,x0,#0xffff")
    masks = {
        "gmi x0,x9,x1\nlsr x0,x0,#16": ([(1,64)],64),
        "gmi x0,x0,x1\nlsr x0,x0,#15": ([(0,64),(1,64)],64),
        "gmi x0,x0,x0\nlsr x0,x0,#16": ([(0,64)],64),
    }
    forms.extend(masks)
    widths.update(masks)
    # Append composite leaves so the instruction inventory keeps stable sites.
    arithmetic_start = len(forms)
    arithmetic = {
        "add x0,x1,x1\nand x0,x0,#1": ([],64),
        "add x0,x1,x1\nubfx x0,x0,#32,#1": ([(1,32)],64),
        "add x0,x1,x1\nubfx x0,x0,#33,#1": ([(1,64)],64),
        "add x0,x1,x1,lsl #1\nand x0,x0,#1": ([(1,32)],64),
        "add x0,x1,w1,sxtb\nubfx x0,x0,#7,#1": ([(1,32)],64),
        "sub x0,x1,w1,sxtb\nand x0,x0,#255": ([],64),
        "sub x0,x1,w1,sxtb\nubfx x0,x0,#8,#1": ([(1,32)],64),
        "sub x0,x1,w1,uxtw\nand x0,x0,#0xffffffff": ([],64),
        "sub x0,x1,w1,uxtw\nubfx x0,x0,#32,#1": ([(1,64)],64),
        "sub x0,x1,w1,uxtw #1\nand x0,x0,#255": ([(1,32)],64),
        "mul x0,x1,x1\nubfx x0,x0,#32,#1": ([(1,32)],64),
        "mul x0,x1,x1\nubfx x0,x0,#33,#1": ([(1,64)],64),
        "mul x0,x1,x1\nand x0,x0,#1": ([(1,32)],64),
        "mul x0,x0,x1\nubfx x0,x0,#32,#1": ([(0,64),(1,64)],64),
        "madd x0,x1,x1,x0\nubfx x0,x0,#32,#1": ([(0,64),(1,32)],64),
        "msub x0,x1,x1,x1\nubfx x0,x0,#32,#1": ([(1,64)],64),
        "madd x0,x1,x1,x1\nand x0,x0,#1": ([],64),
        "msub w0,w1,w1,w1\nand w0,w0,#1": ([],32),
        "smaddl x0,w1,w1,x1\nand x0,x0,#1": ([],64),
        "umsubl x0,w1,w1,x1\nand x0,x0,#1": ([],64),
        "madd x0,x1,x1,x0\nand x0,x0,#1": ([(0,32),(1,32)],64),
        "msub x0,x1,x1,x1\nand x0,x0,#2": ([(1,32)],64),
        "udiv x0,x1,x1\nand x0,x0,#1": ([(1,64)],64),
        "sdiv x0,x1,x1\nand x0,x0,#2": ([],64),
        "udiv x0,x1,x1\nlsr x0,x0,#1": ([],64),
        "sdiv x0,x0,x1\nand x0,x0,#2": ([(0,64),(1,64)],64),
        "cbz w0,1f\nadd x0,x1,x1\nb 2f\n1: mul x0,x1,x1\n2: ubfx x0,x0,#32,#1":
            ([(0,32),(1,32)],64),
        "cbz w0,1f\nadd x0,x1,x1\nb 2f\n1: mov x0,x1\n2: ubfx x0,x0,#32,#1":
            ([(0,32),(1,64)],64),
    }
    # An unused count outside the argument bank must not block recovery.
    arithmetic.update({
        "and x0,x0,#255\ncbz w1,1f\nlsrv x0,x0,x9\nlsr x0,x0,#8\n1: nop":
            ([(0,32),(1,32)],64),
        "mov x0,#7\ncbz w1,1f\nlsrv x0,x0,x9\nlsr x0,x0,#8\n1: nop":
            ([(1,32)],64),
        "mov x0,#256\ncbz w1,1f\nlsrv x0,x0,x1\nlsr x0,x0,#8\n1: nop":
            ([(1,32)],64),
        "mov x0,#257\ncbz w1,1f\nlsrv x0,x0,x1\nlsr x0,x0,#8\nb 2f\n1: lslv x0,x0,x1\nand x0,x0,#255\n2: nop":
            ([(1,32)],64),
        "mov x0,#1\ncbz w1,1f\nlsrv x0,x0,x9\nlsr x0,x0,#8\nb 2f\n1: lslv x0,x0,x1\nand x0,x0,#255\n2: nop":
            ([(1,32)],64),
    })
    arithmetic.update({
        # Carry into bit 8, sign extension and a direct return all keep
        # the corresponding source differences observable.
        "cbz x1,1f\nmov x0,#255\nb 2f\n1: mov x0,#254\n2: add x0,x0,#1\nubfx x0,x0,#8,#1":
            ([(1,64)],64),
        "cbz w1,1f\nmov x0,#128\nb 2f\n1: mov x0,#0\n2: sxtb x0,w0\nlsr x0,x0,#63":
            ([(1,32)],64),
        "cbz w1,1f\nmov x0,#263\nb 2f\n1: mov x0,#519\n2: cbz x1,3f\nand x0,x0,#255\n3: nop":
            ([(1,64)],64),
    })
    uniform = {
        "cbz x1,1f\nmov x0,#263\nb 2f\n1: mov x0,#519\n2: and x0,x0,#255": "7ull",
        "cbz w1,1f\nmov x0,#255\nb 2f\n1: mov x0,#511\n2: add x0,x0,#1\nand x0,x0,#255": "0ull",
        "cbz x9,1f\nmov x0,#129\nb 2f\n1: mov x0,#385\n2: sxtb x0,w0\nlsr x0,x0,#63": "1ull",
        "cbz w1,1f\nmov x0,#258\nb 2f\n1: mov x0,#259\n2: ubfx x0,x0,#8,#1": "1ull",
        "cbz x1,1f\nmov x0,#3\nb 2f\n2: add x0,x0,#4\nret\n1: mov w0,#3\nb 2b": "7ull",
        "cbz w1,1f\nmov w0,#-1\nadd w0,w0,#1\nb 2f\n1: mov x0,#0\n2: add x0,x0,#9": "9ull",
        "tbz x9,#35,1f\nmov x0,#7\nret\n1: mov w0,#7": "7ull",
        "cbnz x1,1f\nmov x0,#9\nmovk x0,#1,lsl #16\nret\n1: mov x0,#1\nlsl x0,x0,#16\nadd x0,x0,#9": "65545ull",
        "mov x0,#0\nmul x0,x0,x9": "0ull",
        "mov x0,#0\nmadd x0,x1,x0,x0": "0ull",
        "mov x0,#0\nudiv x0,x1,x0": "0ull",
        "mov x0,#-1\nbic x0,x1,x0": "0ull",
        "mov x0,#-1\norr x0,x9,x0\nand x0,x0,#255": "255ull",
        "mov w0,#-1\nasrv w0,w0,w9\nand x0,x0,#255": "255ull",
        "mov x0,#0x100000000\numull x0,w0,w1": "0ull",
        "cbz w1,1f\nmov x0,#0\nb 2f\n1: mov x0,#0\n2: mul x0,x0,x9": "0ull",
        "cbz w1,1f\nmov x0,#7\nret\n1: mov x0,#0\nmul x0,x0,x9\nadd x0,x0,#7": "7ull",
    }
    arithmetic.update({
        "mov x0,#-1\norr x0,x1,x0,lsl #1": ([(1,64)],64),
        "mov w0,#-1\norr x0,x1,x0": ([(1,64)],64),
        "mov x0,#0\nmadd x0,x0,x1,x1": ([(1,64)],64),
        "mov x0,#1\nudiv x0,x1,x0": ([(1,64)],64),
    })
    arithmetic.update({body: ([],64) for body in uniform})
    constants.update(uniform)
    forms.extend(arithmetic)
    widths.update(arithmetic)
    # Unequal exits force the scalar proof to select the feasible edge.
    # The same high bit is invisible to W0 and observable through X0.
    folded_edges = {}
    for setup, test, reg, expected in (
            ("mov x0,#0x100000000", "cbz w0", "x", 29),
            ("mov x0,#0x100000000", "cbz x0", "x", 13),
            ("mov w0,#0", "cbnz x0", "w", 13),
            ("mov w0,#7", "cbnz w0", "w", 29),
            ("mov w0,#-1", "tbz x0,#32", "x", 29),
            ("mov x0,#0x100000000", "tbz x0,#32", "x", 13),
            ("mov w0,#0x80000000", "tbnz w0,#31", "w", 29),
            ("mov w0,#0x80000000", "tbnz x0,#63", "w", 13)):
        body = f"{setup}\n{test},1f\nmov {reg}0,#13\nret\n1: mov {reg}0,#29"
        folded_edges[body] = f"{expected}u" if reg == "w" else f"{expected}ull"
        widths[body] = ([],32 if reg == "w" else 64)
    constants.update(folded_edges)
    forms.extend(folded_edges)

    # Equal low halves do not prove equal X results or a known X predicate
    # after a join. Runtime decisions must retain the controlling input.
    runtime_edges = {
        "cbnz w0,1f\nmov w0,#13\nret\n1: mov w0,#29": ([(0,32)],32),
        "tbz x0,#63,1f\nmov x0,#13\nret\n1: mov x0,#29": ([(0,64)],64),
        "cbz w1,1f\nmov x0,#0\nret\n1: mov x0,#0x100000000": ([(1,32)],64),
        "cbz w1,1f\nmov x0,#0\nb 2f\n1: mov x0,#0x100000000\n"
        "2: tbnz x0,#32,3f\nmov w0,#13\nret\n3: mov w0,#29": ([(1,32)],32),
    }
    widths.update(runtime_edges)
    forms.extend(runtime_edges)

    # The entry value is unknown. Only the edge reaching AND fixes its
    # masked bit. Exercise both branch polarities and both successors.
    constrained_bits = {
        "tbz w0,#0,1f\nand w0,w0,#1\nret\n1: mov w0,#1": "1u",
        "tbnz w0,#31,1f\nand w0,w0,#0x80000000\nret\n1: mov w0,#0": "0u",
        "tbz x0,#32,1f\nmov x0,#0\nret\n1: and x0,x0,#0x100000000": "0ull",
        "tbnz x0,#63,1f\nmov x0,#0x8000000000000000\nret\n"
        "1: and x0,x0,#0x8000000000000000": "9223372036854775808ull",
        "tbnz w0,#7,1f\nmov x0,#128\nret\n1: and x0,x0,#128": "128ull",
    }
    forms.extend(constrained_bits)
    folded_edges.update(constrained_bits)
    constants.update(constrained_bits)
    for body,value in constrained_bits.items():
        widths[body] = ([],64 if value.endswith("ull") else 32)

    # A fact about W0 bit 0 says nothing about another bit, W1's bit 0,
    # or the high half of X0. Testing W0 does not zero-extend it.
    unconstrained_bits = {
        "tbnz w0,#0,1f\nand w0,w0,#0x80000000\nret\n1: mov w0,#0": ([(0,32)],32),
        "tbz w0,#0,1f\nand w0,w1,#1\nret\n1: mov w0,#1": ([(0,32),(1,32)],32),
        "tbnz w0,#0,1f\nand x0,x0,#0x8000000000000000\nret\n1: mov x0,#0": ([(0,64)],64),
    }
    forms.extend(unconstrained_bits)
    widths.update(unconstrained_bits)

    # Each AND needs facts from both tests of the original argument.
    # Use explicit MOVZ so every graph has a constant definition.
    partial_bits = {
        "tbz w0,#0,1f\ntbnz w0,#1,1f\nand w0,w0,#3\nret\n1: movz w0,#1": "1u",
        "tbnz x0,#32,1f\ntbz w0,#31,1f\nand x0,x0,#0x180000000\nret\n"
        "1: movz x0,#0x8000,lsl #16": "2147483648ull",
        "tbz x0,#63,1f\ntbz x0,#62,2f\n1: movz x0,#0x8000,lsl #48\nret\n"
        "2: and x0,x0,#0xc000000000000000": "9223372036854775808ull",
        # At a join only the common bits survive. The two exits deliberately
        # disagree so the result depends on proving the second branch.
        "cbz w1,1f\nmovz w0,#1\nb 2f\n1: movz w0,#3\n"
        "2: tbnz w0,#0,3f\nmovz w0,#13\nret\n3: movz w0,#29": "29u",
        "tbz x0,#63,1f\nmovz x0,#1,lsl #32\nb 2f\n1: movz x0,#3,lsl #32\n"
        "2: tbz x0,#32,3f\nmovz x0,#13\nret\n3: movz x0,#29": "13ull",
    }
    forms.extend(partial_bits)
    folded_edges.update(partial_bits)
    constants.update(partial_bits)
    for body,value in partial_bits.items():
        widths[body] = ([],64 if value.endswith("ull") else 32)

    # Bit 31 was never tested, W1 cannot constrain W0, and the constants
    # at the last join disagree on bit 1 despite agreeing on bit 0.
    dynamic_bits = {
        "tbz w0,#0,1f\ntbz w0,#1,1f\nand w0,w0,#0x80000003\nret\n"
        "1: movz w0,#3": ([(0,32)],32),
        "tbz w0,#0,1f\ntbnz w1,#1,1f\nand w0,w0,#3\nret\n1: movz w0,#1": ([(0,32),(1,32)],32),
        "cbz w1,1f\nmovz w0,#1\nb 2f\n1: movz w0,#3\n"
        "2: tbnz w0,#1,3f\nmovz w0,#13\nret\n3: movz w0,#29": ([(1,32)],32),
    }
    forms.extend(dynamic_bits)
    widths.update(dynamic_bits)

    # Only one result bit needs to be known. Keep the same computation and
    # change just the tested bit to observe a live bit of the original X1.
    for setup, branch, known_bit, expected, live_bit, input_bits in (
            ("and x0,x1,#255", "tbnz", 9, 7, 7, 32),
            ("orr x0,x1,#0x100000000", "tbz", 32, 7, 33, 64),
            ("lsr x0,x1,#8", "tbz", 56, 8, 55, 64),
            ("ubfx x0,x1,#12,#4", "tbnz", 4, 7, 3, 32),
            ("orr x0,x1,#128\nsxtb x0,w0", "tbz", 63, 7, 6, 32),
            ("and x0,x1,#255\nrev x0,x0", "tbnz", 55, 7, 56, 32),
            ("orr x0,x1,#1\nrbit x0,x0", "tbnz", 63, 8, 62, 32),
            # EOR sets the shifted-in zero at bit 3 but inverts live bit 4.
            ("lsl x0,x1,#4\neor x0,x0,#24", "tbnz", 3, 8, 4, 32),
            # Carry through eight ones or borrow through nine zeros.
            # Bit 8 is set in both cases, but bit 9 still depends on X1.
            ("lsl x0,x1,#9\norr x0,x0,#255\nadd x0,x0,#1", "tbnz", 8, 8, 9, 32),
            ("lsl x0,x1,#9\nsub x0,x0,#1", "tbz", 8, 7, 9, 32),
            # A shifted byte plus 255 can carry into bit 8 but not bit 9.
            # Negating a shifted ...11 gives ...01 above the three low zeros.
            ("movz x0,#255\nadd x0,x0,x1,lsr #56", "tbz", 9, 8, 8, 64),
            ("orr x0,x1,#3\nsub x0,xzr,x0,lsl #3", "tbnz", 4, 7, 5, 32),
            # UXTB bounds the addend at 510. With SXTB, subtracting
            # (-1 << 2) gives 5 whereas subtracting (1 << 2) gives -3.
            ("movz x0,#511\nadd x0,x0,w1,uxtb #1", "tbnz", 10, 7, 9, 32),
            ("movz x0,#1\nsub x0,x0,w1,sxtb #2", "tbz", 1, 8, 10, 32),
            # W arithmetic discards the carry out of bit 31 before the X test.
            ("orr w0,w1,#0x80000000\nadd w0,w0,#1", "tbnz", 32, 7, 31, 32),
            # Low two bits 00 and 11 give sums 1 and 4, both clear at bit 1.
            # The intermediate input 01 gives 2, so endpoint agreement is unsafe.
            ("and x0,x1,#3\nadd x0,x0,#1", "tbnz", 3, 7, 1, 32)):
        for bit in (known_bit, live_bit):
            body = f"{setup}\n{branch} x0,#{bit},1f\nmovz x0,#7\nret\n1: movz x0,#8"
            forms.append(body)
            if bit == known_bit:
                folded_edges[body] = constants[body] = f"{expected}ull"
                widths[body] = ([],64)
            else:
                runtime_edges[body] = widths[body] = ([(1,input_bits)],64)
    # The guest records X1 as well as X0. A W1 write kills the old X1
    # and zero-extends its output even when the next read is full width.
    # In the final case X1 is both a by-value input and an output reference.
    compute_cases = (
        ("add x1,x0,w1,sxtw\neor w0,w1,w0", "u32", "u64 input0, u32 input1", "s.x0, u32(s.x1)",
         "const u64 value1 = input0 + u64(int(input1));",
         "const u32 value2 = u32(value1) ^ u32(input0);"),
        ("add w1,w0,#1\neor x0,x1,x0", "u64", "u64 input0", "s.x0",
         "const u32 value1 = u32(input0) + 1u;",
         "const u64 value2 = u64(value1) ^ input0;"),
        ("add w1,w0,#3\neor w0,w1,w0", "u32", "u32 input0", "u32(s.x0)",
         "const u32 value1 = input0 + 3u;",
         "const u32 value2 = value1 ^ input0;"),
        ("add x1,x0,x1\neor w0,w1,w0", "u32", "u64 input0, u64 input1", "s.x0, s.x1",
         "const u64 value1 = input0 + input1;",
         "const u32 value2 = u32(value1) ^ u32(input0);"),
    )
    first_compute = len(forms)
    forms.extend(case[0] for case in compute_cases)
    state_cases = ["add x1,x0,x1\n" + tail for tail in
                   ("adc x0,x1,x0", "sbc x0,x1,x0", "csel x0,x1,x0,eq")]
    forms.extend(state_cases)

    # Both registers are observed at every return. A W1 write clears the
    # high half, whereas skipping the write preserves the entire input.
    control_cases = (
        ("add x1,x1,#5\ncbz x0,1f\nadd x0,x0,x1\n1: ret",
         ("if (", "const u64 local1 = input1 + 5ull;", "result = result + local1;"), 1),
        ("cbz x0,1f\nadd w1,w0,#3\nb 2f\n1: sub x1,x1,#5\n2: eor x0,x0,x1",
         ("if (", "} else {", "result = result ^ local1;"), 1),
        ("tbz x0,#0,1f\nadd w1,w0,#7\n1: add x0,x0,x1",
         ("if (", "local1 = input1;", "result = result + local1;"), 1),
        # The high two bits plus one give exactly one to four iterations.
        ("lsr x1,x1,#62\nadd x1,x1,#1\n1: add x0,x0,x1\nsub x1,x1,#1\ncbnz x1,1b",
         ("do {", "result = result + local1;", "local1 = local1 - 1ull;", "} while ("), 1),
        ("cbz x0,1f\nadd x1,x1,#9\neor x0,x0,x1\nret\n"
         "1: sub x1,x1,#3\nadd x0,x0,x1", ("if (",), 2),
    )
    first_control = len(forms)
    forms.extend(body for body,_,_ in control_cases)

    # The first temporary is local to one arm. The second feeds both
    # arms from their enclosing scope. Both diamonds share a single exit.
    private_cases = (
        ("cbz w1,1f\nadd w0,w1,#3\neor w0,w0,w1\nb 2f\n1: mov w0,#9\n2: nop",
         ("if (", "const u32 value2 = input1 + 3u;", "value2 ^ input1"), "u32 value2;"),
        ("add x0,x1,#5\ncbz x1,1f\neor x0,x0,x1\nb 2f\n1: sub x0,x0,#3\n2: nop",
         ("const u64 value1 = input1 + 5ull;", "if (", "value1 ^ input1", "} else {",
          "value1 - 3ull;"), "u64 value1;"),
        # A shared Phi needs writable storage before the branch.
        ("cbz w1,1f\nadd w0,w1,#3\nb 2f\n1: mov w0,#7\n2: eor w0,w0,w1",
         ("u32 value2;", "if (", "value2 = ", "} else {", "value2 = ", "value2 ^ input1"),
         "const u32 value2"),
        # One static definition executes three times. Its final value
        # escapes the do block and must remain visible after the latch.
        ("mov x1,#3\n1: add x0,x1,#7\nsub x1,x1,#1\ncbnz x1,1b\nadd x0,x0,#9",
         ("u64 value2;", "do {", "value2 = ", "} while (", "value2 + 9ull;"),
         "const u64 value2"),
        # Both definitions and their merged use are inside the outer guard.
        # The shared suffix keeps the bypass from becoming an early return.
        ("cbz x1,2f\ntbz x0,#0,1f\nadd x0,x0,#5\nb 3f\n1: sub x0,x0,#3\n"
         "3: eor x0,x0,x1\n2: add x0,x0,#9",
         ("\n  if (", "\n    u64 value3;", "\n    if (", "value3 = ", "} else {",
          "value3 = ", "\n    }", "value3 ^ input1;", "\n  }", " + 9ull;"),
         "\n  u64 value3;"),
        # The bypass now supplies the entry definition to the same Phi.
        # The XOR consumes it after the outer guard, requiring outer storage.
        ("add x0,x0,#11\ncbz x1,2f\ntbz x0,#0,1f\nadd x0,x0,#5\nb 2f\n"
         "1: sub x0,x0,#3\n2: eor x0,x0,x1",
         ("\n  u64 value1;", "value1 = ", "\n  if (", "\n    if (", "value1 = ",
          "} else {", "value1 = ", "\n  }", "value1 ^ input1;"),
         "\n    u64 value1;"),
    )
    first_private = len(forms)
    forms.extend(body for body,_,_ in private_cases)
    # Hold both low halves fixed while independently changing each high
    # half, including a carry across bit 31 and a masked shift distance.
    data.extend((a | 0xffffffff, b | 33)
                for a in (0, 0x8123456700000000)
                for b in (0, 0xfedcba9800000000))
    vectors = [(a, b, flags) for a, b in data for flags in range(16)]
    program = "".join(function(f"probe{i}", form+"\nret") for i, form in enumerate(forms))
    assemble("integer", program, INTEGER_ARCH)
    baseline = export("integer.o", "integer-base", 3)
    assert all("source" in row for row in baseline[:base_count])
    assert all(row["refused"] == "requires_cssc" for row in baseline[base_count:flag_start])
    assert all(row["refused"] == "requires_flagm" for row in baseline[flag_start:flag2_start])
    assert all(row["refused"] == "requires_flagm2" for row in baseline[flag2_start:crc_start])
    assert all(row["refused"] == "requires_crc" for row in baseline[crc_start:hbc_start])
    assert all(row["refused"] == "requires_hbc" for row in baseline[hbc_start:mte_start])
    assert all(row["refused"] == "requires_mte" for row in baseline[mte_start:arithmetic_start])
    assert all("source" in row for row in baseline[arithmetic_start:])
    partial = export("integer.o", "integer-partial", 3, profile="arm64+cssc+flagm")
    assert all("source" in row for row in partial[:flag2_start])
    assert all(row["refused"] == "requires_flagm2" for row in partial[flag2_start:crc_start])
    assert all(row["refused"] == "requires_crc" for row in partial[crc_start:hbc_start])
    assert all(row["refused"] == "requires_hbc" for row in partial[hbc_start:mte_start])
    assert all(row["refused"] == "requires_mte" for row in partial[mte_start:arithmetic_start])
    assert all("source" in row for row in partial[arithmetic_start:])
    invalid = call(cli,"d","--json","--target-profile=unknown","integer.o","-o","invalid-profile",code=1)
    assert json.loads(invalid)["error"] == "unsupported_profile"
    assert not (root/"invalid-profile").exists()
    rows = export("integer.o", "integer-output", profile=INTEGER_PROFILE)
    assert [r["symbol"] for r in rows] == [f"probe{i}" for i in range(len(forms))]
    projections = {
        "add w0,w0,w1\neor x0,x0,x1": ([(0,32),(1,64)],64),
        "add x0,x0,x1\neor w0,w0,w1": ([(0,32),(1,32)],32),
        "mov w0,#42": ([],32),
        "smaddl x0,w0,w1,x0": ([(0,64),(1,32)],64),
        "bfm x0,x1,#0,#63": ([(1,64)],64),
        "bfm x0,x1,#4,#11": ([(0,64),(1,32)],64),
        "sbfm x0,x1,#63,#63": ([(1,64)],64),
        "sbfm x0,x1,#4,#11": ([(1,32)],64),
        "extr x0,x0,x1,#0": ([(1,64)],64),
        "movk w0,#0x8123,lsl #0": ([(0,32)],32),
        "add x0,x1,#1": ([(1,64)],64),
        "add x0,x0,w1,sxtw #4": ([(0,64),(1,32)],64),
    }
    projections.update({
        "add x0,x0,#1\ncbz x0,1f\nmov w0,#8\nb 2f\n1: mov w0,#6\n2: nop": ([(0,64)],32),
        "cbz w1,1f\nmov w0,#9\n1: nop": ([(0,64),(1,32)],64),
        "cbz w1,1f\nmov w0,#11\nb 2f\n1: mov w0,#7\n2: nop": ([(1,32)],32),
        "and x0,x0,#7\n1: cbz x0,2f\nsub x0,x0,#1\nb 1b\n2: nop": ([(0,32)],64),
        "cbnz x1,1f\nmov x0,#2\nret\n1: mov x0,#4": ([(1,64)],64),
    })
    projections.update({
        "rbit w0,w1\nnop\nudiv x0,x0,x1\nnop": ([(1,64)],64),
        "clz x0,x0\nsdiv x0,x0,x1\nsmulh x0,x1,x0": ([(0,64),(1,64)],64),
        "cbz x1,1f\nclz w0,w1\nb 2f\n1: rev x0,x1\n2: umulh x0,x0,x1": ([(1,64)],64),
        "abs w0,w1": ([(1,32)],32),
        "smax x0,x1,#-128": ([(1,64)],64),
        "crc32cx w0,w0,x1": ([(0,32),(1,64)],32),
        "crc32b w0,w1,w0": ([(0,32),(1,32)],32),
        "add w0,w0,w1\ncrc32cx w0,w1,x0": ([(0,32),(1,32)],32),
        "rev x0,x0\ncrc32x w0,w0,x0": ([(0,64)],32),
        "cbz w1,1f\ncrc32cx w0,w1,x0\nb 2f\n1: mov w0,#1\n2: nop": ([(0,64),(1,32)],32),
    })
    for op in ("smulh", "umulh"):
        projections[f"{op} x0,xzr,x1"] = ([],64)
        projections[f"{op} x0,x0,xzr"] = ([],64)
    projections["gmi x0,x0,x1"] = ([(0,64),(1,64)],64)
    projections["gmi x0,x1,xzr"] = ([(1,64)],64)
    projections["gmi x0,x0,x1\nand x0,x0,#0xffff"] = ([(0,64),(1,32)],64)
    assert "scalar_projection" not in rows[forms.index("gmi x0,sp,xzr")]
    projections["subp x0,x0,x1"] = ([(0,64),(1,64)],64)
    for body in ("subp x0,sp,x1", "subp x0,x0,sp", "subps x0,x0,x1"):
        assert "scalar_projection" not in rows[forms.index(body)]
    for body in visible_flags + ["mov w1,w1\nmov w0,#7", "mov x1,x1", "nop", "eor xzr,x0,x1"]:
        assert "scalar_projection" not in rows[forms.index(body)]
    for body,value in constants.items():
        source = (root/"integer-output"/rows[forms.index(body)]["source"]).read_text()
        assert f"return {value};" in source and "value1" not in source, (body,source)
        if body in folded_edges:
            assert re.search(r"\bu(?:32|64) scalar_\d+\(\) \{", source), (body,source)
            assert "if (" not in source and "?" not in source, (body,source)
    for body in runtime_edges:
        source = (root/"integer-output"/rows[forms.index(body)]["source"]).read_text()
        assert "if (" in source or "?" in source, (body,source)
    for body in folded_cssc:
        source = (root/"integer-output"/rows[forms.index(body)]["source"]).read_text()
        assert "_max(" not in source and "_min(" not in source, (body,source)
    projections.update(widths)
    for reg, bits in (("w", 32), ("x", 64)):
        for op in ("csel", "csinc", "csinv", "csneg"):
            for cond in ("al", "nv"):
                projections[f"{op} {reg}0,{reg}0,{reg}1,{cond}"] = ([(0,bits)],bits)
    for body in unused:
        if "x9" in body and "cbz w1" in body:
            row = rows[forms.index(body)]
            source = (root/"integer-output"/row["source"]).read_text()
            assert "input9" not in source, (body, source)
            if unused[body][0]:
                assert "u32 result;" in source and "if (" in source, (body,source)
            else:
                expected = body.rsplit("mov w0,#",1)[1]
                assert f"return {expected}u;" in source and "if (" not in source, (body,source)
    for body in conditional_aliases:
        assert "scalar_projection" not in rows[forms.index(body)], body
    for op in ("lslv", "lsrv", "asrv", "rorv"):
        projections[f"{op} x0,x0,x1"] = ([(0,64),(1,32)],64)
    for body, (inputs, bits) in projections.items():
        row = rows[forms.index(body)]
        assert row.get("scalar_projection") == {
            "inputs": [{"register": reg, "bits": width} for reg, width in inputs],
            "result_register": 0, "result_bits": bits,
        }, (body, row)
    for body in ("add x0,x0,#1\nadds x0,x0,x1", "add x1,x0,x1\neor w0,w1,w0\nsub x1,x1,x0"):
        assert "scalar_projection" not in rows[forms.index(body)]
    for index,body in enumerate(state_cases, first_compute + len(compute_cases)):
        row = rows[index]
        source = (root/"integer-output"/row["source"]).read_text()
        assert "scalar_projection" not in row and "compute_" not in source, (body,source)
        assert ("s.z" if "csel" in body else "s.c") in source, (body,source)
    for index,(body,result,params,args,first,second) in enumerate(compute_cases, first_compute):
        row = rows[index]
        assert "scalar_projection" not in row, (body,row)
        source = (root/"integer-output"/row["source"]).read_text()
        helper = f"compute_{index}"
        signature = f"{result} {helper}({params}, u64& output1) {{"
        assert signature in source, (body,source)
        computation = source.split(signature, 1)[1].split("}", 1)[0]
        assert computation.split() == (
            f"{first} {second} output1 = value1; return value2;").split(), (body,source)
        assert f"s.x0 = {helper}({args}, s.x1);" in source, (body,source)
    for index,(body,required,exits) in enumerate(control_cases, first_control):
        row = rows[index]
        assert "scalar_projection" not in row, (body,row)
        source = (root/"integer-output"/row["source"]).read_text()
        helper = f"compute_{index}"
        signature = f"u64 {helper}(u64 input0, u64 input1, u64& output1) {{"
        assert signature in source, (body,source)
        # Keep nested blocks and all early returns, excluding the state adapter.
        computation, end, adapter = source.split(signature, 1)[1].partition("\n}\n")
        assert end and "s." not in computation and "goto " not in computation, (body,source)
        assert all(token in computation for token in required), (body,source)
        assert computation.count("return ") == computation.count("output1 =") == exits, (body,source)
        assert len(re.findall(r"output1 = local1;\s*return result;", computation)) == exits, (body,source)
        assert f"s.x0 = {helper}(s.x0, s.x1, s.x1);" in adapter, (body,source)
    for index,(body,ordered,excluded) in enumerate(private_cases, first_private):
        source = (root/"integer-output"/rows[index]["source"]).read_text()
        assert excluded not in source and "goto " not in source, (body,source)
        start = 0
        for token in ordered:
            pos = source.find(token, start)
            assert pos >= 0, (body,token,source)
            start = pos + len(token)
    print("Scalar projections:", sum("scalar_projection" in r for r in rows), "of", len(rows))
    for index,(body,required,excluded) in enumerate(layouts, first_layout):
        if index >= first_layout + flag_layout:
            assert "scalar_projection" not in rows[index], (body, rows[index])
        source = (root/"integer-output"/rows[index]["source"]).read_text()
        assert all(token in source for token in required), (body,source)
        assert all(token not in source for token in excluded), (body,source)
        if "[&s] {" in required:
            assert source.count("[&s] {") == source.count("}();") == 1, source
            assert source.index("[&s] {") < source.index("return;") < source.index("}();") < source.index("add_flags("), source
    cpp = """#include <cstdio>
#include <cstdlib>
#include <bit>
#include <type_traits>
template<unsigned Width, unsigned Polynomial, class Word>
unsigned checksum(unsigned state, Word input) {
    for (unsigned i=0;i<Width;++i) {
        const bool feedback=(state ^ input)&1;
        state=(state>>1) ^ (feedback ? Polynomial : 0u);
        input >>= 1;
    }
    return state;
}
template<unsigned Width, class Word> unsigned crc32_update(unsigned s, Word v){
    return checksum<Width,0xedb88320u>(s,v);
}
template<unsigned Width, class Word> unsigned crc32c_update(unsigned s, Word v){
    return checksum<Width,0x82f63b78u>(s,v);
}
template<class T> T ctz(T x){return std::countr_zero(x);}
template<class T> T popcount(T x){return std::popcount(x);}
template<class T> auto signed_value(T x){return std::bit_cast<std::make_signed_t<T>>(x);}
template<class T> T clz(T x){return std::countl_zero(x);}
template<class T> T count_leading_sign_bits(T x){
    return (signed_value(x)<0 ? std::countl_one(x) : std::countl_zero(x))-1;
}
template<class T> T reverse_bits(T x){
    T r=0;
    for(unsigned i=0;i<sizeof(T)*8;++i){r=(r<<1)|(x&1);x>>=1;}
    return r;
}
template<unsigned bytes,class T> T reverse_groups(T x){
    T r=0;
    for(unsigned i=0;i<sizeof(T);++i)
        r|=((x>>(8*i))&255)<<(8*(i^(bytes-1)));
    return r;
}
template<class T> T byteswap(T x){return reverse_groups<sizeof(T)>(x);}
template<class T> T reverse_bytes_per_16(T x){return reverse_groups<2>(x);}
template<class T> T reverse_bytes_per_32(T x){return reverse_groups<4>(x);}
template<class T> T lsl(T x,unsigned n){return x<<n;}
template<class T> T lsr(T x,unsigned n){return x>>n;}
template<class T> T asr(T x,unsigned n){return signed_value(x)>>n;}
template<class T> T ror(T x,unsigned n){return std::rotr(x,int(n));}
template<class T> T asr_masked(T x,T n){return signed_value(x)>>(n%(sizeof(T)*8));}
template<class T> T ror_masked(T x,T n){return std::rotr(x,int(n%(sizeof(T)*8)));}
template<class T> T unsigned_multiply_high(T a,T b){
    const T mask=0xffffffffULL;
    const T x=a>>32,y=b>>32,u=a&mask,v=b&mask;
    const T middle=x*v+((u*v)>>32);
    return x*y+(middle>>32)+(((middle&mask)+u*y)>>32);
}
template<class T> T signed_multiply_high(T a,T b){
    return unsigned_multiply_high(a,b)-((a>>63)?b:0)-((b>>63)?a:0);
}
template<class T> T sdiv_wrap_zero(T a,T b){
    if(!b) return 0;
    if(b==~T(0)) return T(0)-a;
    return signed_value(a)/signed_value(b);
}
template<class T> T abs_wrap(T x){return signed_value(x)<0 ? T(0)-x : x;}
template<class T> T signed_max(T x,T y){return signed_value(x)>signed_value(y)?x:y;}
template<class T> T signed_min(T x,T y){return signed_value(x)<signed_value(y)?x:y;}
template<class T> T unsigned_max(T x,T y){return x>y?x:y;}
template<class T> T unsigned_min(T x,T y){return x<y?x:y;}
using u32 = unsigned;
using u64 = unsigned long long;
struct RegisterState { u64 x0,x1; bool n,z,c,v; u64 sp; };
void set_nzcv(RegisterState& s, unsigned bits){
    s.n=bits&8; s.z=bits&4; s.c=bits&2; s.v=bits&1;
}
void merge_nzcv(RegisterState& s,u64 value,unsigned mask){
    unsigned old=(s.n<<3)|(s.z<<2)|(s.c<<1)|s.v;
    set_nzcv(s,(old&~mask)|(value&mask));
}
template<unsigned width> void evaluate_flags(RegisterState& s,u32 value){
    s.n=(value>>(width-1))&1;
    s.z=(value&((1u<<width)-1))==0;
    s.v=s.n!=bool((value>>width)&1);
}
template<class T> T add_carry_flags(RegisterState& s,T a,T b,bool carry){
    T partial=a+b, result=partial+T(carry);
    s.n=signed_value(result)<0;
    s.z=result==0;
    s.c=partial<a || result<partial;
    s.v=signed_value(T(~(a^b)&(a^result)))<0;
    return result;
}
template<class T> void logical_flags(RegisterState& s,T x){
    s.n=signed_value(x)<0; s.z=x==0; s.c=s.v=false;
}
template<class T> void add_flags(RegisterState& s,T a,T b){add_carry_flags(s,a,b,false);}
template<class T> void sub_flags(RegisterState& s,T a,T b){add_carry_flags(s,a,T(~b),true);}
"""
    cpp += "\n".join((root/"integer-output"/r["source"]).read_text() for r in rows)
    cpp += "int main(int argc,char** argv){void (*cases[])(RegisterState&)={"+",".join(r["id"] for r in rows)+"};\n"
    cpp += "const u64 inputs[][3]={"+",".join(f"{{{a}ull,{b}ull,{f}}}" for a,b,f in vectors)+"};\n"
    cpp += """if(argc!=3) return 3;
    const u64 entry_sp=std::strtoull(argv[1],nullptr,10);
    const auto count=std::strtoul(argv[2],nullptr,10);
    if(count>sizeof(cases)/sizeof(cases[0])) return 4;
    for(unsigned long i=0;i<count;++i) for(auto &v: inputs){
    auto run=cases[i];
    auto f=v[2];
    RegisterState s{v[0],v[1],bool(f&8),bool(f&4),bool(f&2),bool(f&1),entry_sp};
    run(s);
    if(s.sp!=entry_sp) return 2;
    u64 flags=(u64(s.n)<<31)|(u64(s.z)<<30)|(u64(s.c)<<29)|(u64(s.v)<<28);
    u64 output[]={s.x0,s.x1,flags};
    if(std::fwrite(output,sizeof(output),1,stdout)!=1) return 1;
    }}
"""
    (root/"integer.cc").write_text(cpp)
    call("ccache", sys.argv[2], "-std=c++20", "-O2", "-c", "integer.cc", "-o", "integer-host.o")
    call(sys.argv[2], "integer-host.o", "-o", "integer-host")
    outcomes = {i:({1} if op=="b" else {0,1}) for i,op in enumerate(decisions,first_decision)}
    outcomes.update({i:({1} if cc in ("al","nv") else {0,1})
                     for i,cc in enumerate(conditions,hbc_start)})
    integer_profiles(forms,program,rows,baseline,base_count,vectors,outcomes)


def check():
    # Full-width identity must preserve saved registers, but cannot repair
    # a prior clobber. A W write loses the incoming upper half.
    assemble("preserve", function("self", "mov x19,x19\nsub x30,x30,#0\nmov w0,#9\nret") +
             function("narrow", "mov w19,w19\nret") +
             function("dirty", "mov x19,x0\nmov x19,x19\nret"))
    kept, narrow, dirty = export("preserve.o", "preserve-out", 3)
    assert kept["scalar_projection"] == {"inputs": [], "result_register": 0, "result_bits": 32}
    assert narrow["refused"] == dirty["refused"] == "preserved_register_modified"
    # Only use independently authored instructions and a freestanding exit harness.
    code = function("mix", """add w0,w0,w1
    cbz w0, 1f
    eor w0,w0,#0xff
1:  ret""")
    versions = ["armv8-a"] + [f"armv8.{i}-a" for i in range(1,10)]
    versions += ["armv9-a"] + [f"armv9.{i}-a" for i in range(1,8)]
    # HBC was introduced on separate minor releases of the two architecture lines.
    def branches(prefix):
        conditions = "eq ne cs cc mi pl vs vc hi ls ge lt gt le al nv".split()
        return "".join(function("branch_"+cc, f"{prefix}.{cc} 1f\n"+
                                (" .byte 192,3,95,214" if cc in ("al","nv") else "add x0,x0,#1")+
                                "\n1: ret") for cc in conditions)
    assemble("regular",branches("b"),versions[0])
    regular = export("regular.o","regular-out")
    branch_reference = [(root/"regular-out"/r["source"]).read_bytes() for r in regular]
    assert len(branch_reference)==16
    (root/"consistent.S").write_text(branches("bc"))
    (root/"branch_ops.S").write_text(function("branch_ops",
        "cbbge w0,w1,1f\ncbhhi w0,w1,1f\ncblt x0,#63,1f\n1: ret"))
    for index, arch in enumerate(versions):
        enabled = arch in ("armv9.6-a","armv9.7-a")
        call("ccache","aarch64-linux-gnu-gcc","-Wa,-march="+arch,
             "-c","branch_ops.S","-o","branch_ops.o",code=0 if enabled else 1)
        if enabled:
            [entry] = export("branch_ops.o",f"branch-ops-{index}",profile="arm64+cmpbr")
            assert "source" in entry
        supports_hbc = arch in ("armv8.8-a","armv8.9-a") or arch.startswith("armv9.") and arch not in ("armv9.1-a","armv9.2-a")
        call("ccache","aarch64-linux-gnu-gcc","-Wa,-march="+arch,
             "-c","consistent.S","-o","consistent.o",code=0 if supports_hbc else 1)
        if supports_hbc:
            off=export("consistent.o",f"hbc-off{index}",3)
            assert len(off)==16 and all(r["refused"]=="requires_hbc" for r in off)
            directory=f"hbc-on{index}"
            on=export("consistent.o",directory,profile="arm64+hbc")
            assert [(root/directory/r["source"]).read_bytes() for r in on]==branch_reference

        flags = function("flag_probe", "adcs w0,w0,w1\nccmn x0,x1,#15,ne\nccmp w1,#31,#0,eq\nsbc x0,x0,x1\nldaxr x0,[x3]\nstlxr w2,x1,[x3]\ndmb ish\ndsb sy\nisb\nldxp x0,x1,[x3]\nstxp w2,x0,x1,[x3]\nclrex\nret")
        indexed = function("indexed_probe", "str x0,[x3,w2,uxtw #3]\nldrsh x1,[x3,w2,sxtw #1]\nldr w0,[x3,x2,lsl #2]\nldrb w2,[x3,x2,sxtx]\nret")
        assemble("mix", code+flags+indexed, arch)
        name = f"obj{index}"
        [entry, flag_entry, indexed_entry] = export("mix.o", name)
        assert indexed_entry["symbol"] == "indexed_probe"
        indexed_source = (root/name/indexed_entry["source"]).read_text()
        if index == 0:
            indexed_reference = indexed_source
        assert indexed_source == indexed_reference
        assert flag_entry["symbol"] == "flag_probe"
        flag_source = (root / name / flag_entry["source"]).read_text()
        if index == 0:
            flag_reference = flag_source
        assert flag_source == flag_reference
        assert entry["offset"] == 0 and entry["symbol"] == "mix"
        current = (root / name / entry["source"]).read_text()
        if index == 0:
            reference = current
        assert current == reference
        # Pin assembler expectations separately from the input decoder profile.
        cssc = function("count_bits", "cnt x0,x1\nret")
        defaults_on = arch in {"armv8.9-a", "armv9.4-a", "armv9.5-a", "armv9.6-a", "armv9.7-a"}
        (root/"count.S").write_text(cssc)
        call("ccache", "aarch64-linux-gnu-gcc", "-Wa,-march="+arch,
             "-c", "count.S", "-o", "count.o", code=0 if defaults_on else 1)
        if not defaults_on:
            assemble("count", cssc, arch+"+cssc")
        [disabled] = export("count.o", name+"-off", 3)
        assert disabled["refused"] == "requires_cssc"
        [enabled] = export("count.o", name+"-on", profile="arm64+cssc")
        source = (root/(name+"-on")/enabled["source"]).read_text()
        assert "u64 scalar_0(u64 input1)" in source and "return popcount(input1);" in source
        assert "s.x0 = scalar_0(s.x1);" in source
        half = function("half", "fmov h31,w0\nfmin h1,h31,h0\nfcmp h1,#0.0\nret")
        (root/"half.S").write_text(half)
        call("ccache", "aarch64-linux-gnu-gcc", "-Wa,-march="+arch,
             "-c", "half.S", "-o", "half.o", code=0 if arch.startswith("armv9") else 1)
        if not arch.startswith("armv9"):
            assemble("half", half, arch+"+fp16")
        [off] = export("half.o",name+"-half-off",3)
        assert off["refused"] == "requires_fp16"
        [on] = export("half.o",name+"-half-on",profile="arm64+fp16")
        half_code=(root/(name+"-half-on")/on["source"]).read_bytes()
        if index == 0:
            reference_half=half_code
        assert half_code == reference_half
        # The byte forms are baseline SIMD. The doubleword form has
        # an independent extension gate even for the same opcode family.
        byte_body = function("byte_product", "pmul v0.8b,v1.8b,v2.8b\npmull2 v0.8h,v0.16b,v2.16b\nret")
        assemble("byte_product",byte_body,arch)
        [byte_row] = export("byte_product.o",name+"-byte-product")
        assert "source" in byte_row
        wide_body = function("long_product", "pmull v0.1q,v1.1d,v2.1d\npmull2 v0.1q,v0.2d,v2.2d\nret")
        assemble("long_product",wide_body,arch+"+crypto")
        [off] = export("long_product.o",name+"-product-off",3,profile="arm64+crc")
        assert off["refused"]=="requires_pmull"
        [on] = export("long_product.o",name+"-product-on",profile="arm64+pmull")
        assert "source" in on
        # On the v8 line FP16FML is not enabled by the bare architecture.
        body = function("widen", "fmlal v0.4s,v1.4h,v2.4h\nfmlsl2 v0.2s,v1.2h,v2.h[7]\nret")
        (root/"widen.S").write_text(body)
        call("ccache","aarch64-linux-gnu-gcc","-Wa,-march="+arch,
             "-c","widen.S","-o","widen.o",code=0 if arch.startswith("armv9") else 1)
        if not arch.startswith("armv9"):
            assemble("widen",body,arch+("+fp16" if index>=4 else "+fp16fml"))
        [off] = export("widen.o",name+"-widen-off",3,profile="arm64+fp16")
        assert off["refused"]=="requires_fp16fml"
        [on] = export("widen.o",name+"-widen-on",profile="arm64+fp16fml")
        assert "source" in on
        # Armv9-A includes dot products, while integer matrix operations
        # first become a default on the v9 line in Armv9.1-A.
        for suffix,body,first in (("dotprod","sdot v0.4s,v1.16b,v2.4b[3]",4),
                                  ("jscvt","fjcvtzs w0,d1",3),
                                  ("fcma","fcadd v0.2s,v1.2s,v2.2s,#90\nfcmla v0.4s,v1.4s,v2.s[1],#270",3),
                                  ("rdm","sqrdmlah v0.4h,v1.4h,v2.4h",1),
                                  ("i8mm","smmla v0.4s,v1.16b,v2.16b",11 if arch.startswith("armv9") else 6),
                                  ("crc","crc32b w0,w1,w0\ncrc32cx w0,w0,x1",1),
                                  ("sb","sb",5),("lse","ldadd x0,x1,[x2]\ncasal x0,x1,[x2]\ncaspal x0,x1,x2,x3,[x4]",1),
                                  ("lor","ldlar x0,[x1]\nstllr x0,[x1]",1),
                                  ("rcpc","ldapr x0,[x1]",3),
                                  ("rcpc2","ldapur x0,[x1,#8]\nstlur x0,[x1,#8]",4),
                                  ("flagm","cfinv\nrmif x0,#3,#7\nsetf8 w1\nsetf16 w0",4),
                                  ("flagm2","axflag\nxaflag",5)):
            (root/"flags.S").write_text(function("flags",body+"\nret"))
            call("ccache","aarch64-linux-gnu-gcc","-Wa,-march="+arch,
                 "-c","flags.S","-o","flags.o",code=0 if index>=first else 1)
            if index>=first:
                [entry]=export("flags.o",name+"-"+suffix,profile="arm64+"+suffix)
                assert "source" in entry
                if suffix in ("dotprod","i8mm") and index==first:
                    other = "dotprod" if suffix=="i8mm" else "i8mm"
                    [off]=export("flags.o",name+"-"+suffix+"-off",3,profile="arm64+"+other)
                    assert off["refused"]=="requires_"+suffix
                if suffix in ("crc","sb","lse","lor","rcpc","rcpc2","rdm","fcma","jscvt") and index==first:
                    previous = "arm64+rcpc" if suffix=="rcpc2" else "arm64"
                    [off]=export("flags.o",name+"-"+suffix+"-off",3,profile=previous)
                    assert off["refused"]=="requires_"+suffix
    print("Base, CMPBR, PMULL, RDM, FCMA, JSCVT, FP16FML, DotProd, I8MM, CRC, FP16, CSSC, FlagM, FlagM2, SB, HBC, LSE, LOR, RCpc and RCpc2 feature profiles:", len(versions))
    assemble("start", """.text
.global _start
_start:
mov w0, #40
mov w1, #2
bl mix
mov x8, #93
svc #0
""")
    call("aarch64-linux-gnu-ld", "-static", "-o", "app", "start.o", "mix.o")
    assert json.loads(call(cli, "i", "--json", "app"))["machine"] == "arm64"
    [linked, linked_flags, linked_indexed] = export("app", "linked")
    assert (root/"linked"/linked_indexed["source"]).read_text() == indexed_reference
    assert (root/"linked"/linked_flags["source"]).read_text() == flag_reference
    assert linked["va"] > 0
    source = (root / "linked" / linked["source"]).read_text()
    assert source == reference
    expected = 42 ^ 255
    call("qemu-aarch64", "app", code=expected)
    harness = """using u32 = unsigned;
struct RegisterState { unsigned long long x0,x1; };
""" + source + """
int main() {
  for (u32 x : {0u,1u,40u,0xffffffffu}) {
    for (u32 y : {0u,1u,2u,0xfffffffeu}) {
      RegisterState s{x,y};
      function_0(s);
      if (s.x0 != (x+y ? ((x+y)^255u) : 0u)) return 1;
    }
  }
  RegisterState s{40,2};
  function_0(s);
  return s.x0;
}
"""
    (root / "check.cc").write_text("#include <initializer_list>\n" + harness)
    call("ccache", sys.argv[2], "-std=c++20", "-c", "check.cc", "-o", "check.o")
    call(sys.argv[2],"check.o","-o","check")
    call(root / "check", code=expected)
    assemble("bad", function("indirect","br x0") + function("unresolved","bl other\nret") +
             function("outside","b .+8") + function("future",".inst 0xffffffff\nret"))
    rows = export("bad.o","negative",3)
    assert [r["refused"] for r in rows] == ["unproven_register_target","unresolved_relocation",
                                           "external_target","unknown_encoding"]
    assert not list((root / "negative").glob("*.pseudo.c"))
    assemble("separate",function("one","add x0,x0,#1\nret") +
             function("two","sub x0,x0,#1\nret").replace(".text\n",'.section .second,"ax"\n'))
    first,second = export("separate.o","sections")
    assert first["section"] != second["section"] and first["offset"] == second["offset"] == 0
    # Independent assembler and ABI checks exercise the actual composition root.
    assemble("returns", function("good","cbz x0,1f\nret\n1: ret") +
             function("bad_link","cbz x0,1f\nret\n1: ret x1") +
             function("bad_alias","cbz x0,1f\nret\n1: mov w19,w1\nret") +
             function("unreachable","b 1f\nmov x30,x1\n1: ret") +
             function("stack","add sp,sp,#16\nret"))
    rows = export("returns.o","returns_output",3)
    assert [r.get("refused") for r in rows] == [
        None, "nonstandard_return", "preserved_register_modified", None, "stack_above_entry"]
    assert [r["byte_offset"] for r in rows if "refused" in r] == [8, 8, 0]
    assert rows[0]["instructions"] == 3 and rows[3]["instructions"] == 2
    assemble("fixups", function("adjacent","bl external") + function("after","ret"))
    first, second = export("fixups.o", "adjacent", 3)
    assert first["refused"] == "unresolved_relocation" and "source" in second
    data = (root / "fixups.o").read_bytes()
    section_table = struct.unpack_from("<Q",data,40)[0]
    count = struct.unpack_from("<H",data,60)[0]
    relocation = next(p for p in range(section_table,section_table+64*count,64)
                      if struct.unpack_from("<I",data,p+4)[0]==4)
    where = struct.unpack_from("<Q",data,relocation+24)[0]
    for at, width, key in [(relocation+40,4,"relocation_link"),(where+12,4,"relocation_symbol"),
                           (where,8,"relocation_target")]:
        altered = bytearray(data)
        altered[at:at+width] = b"\xff"*width
        (root/"invalid.o").write_bytes(altered)
        assert json.loads(call(cli,"i","--json","invalid.o",code=1))["error"] == key
    original = (root / "app").read_bytes()
    for offset, replacement in [(4,b"\x01"),(5,b"\x03"),(6,b"\x02"),(7,b"\x09"),(8,b"\x01"),
                                (16,b"\x04"),(20,b"\x02"),(48,b"\x01"),(18,b"\x3e"),(40,b"\xff"*8),(54,b"\x08"),(58,b"\x10")]:
        mutated = bytearray(original)
        mutated[offset:offset+len(replacement)] = replacement
        (root / "broken").write_bytes(mutated)
        assert "error" in json.loads(call(cli,"i","broken","--json",code=1))


if __name__ == "__main__":
    cli = Path(sys.argv[1]).resolve()
    for tool in ("ccache","aarch64-linux-gnu-gcc","aarch64-linux-gnu-ld","qemu-aarch64"):
        if not shutil.which(tool):
            print("missing", tool)
            sys.exit(77)
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        check()
        compare_operand_branches()
        compare_operand_branches(local=True)
        if sys.byteorder == 'little':
            compare_integer_execution()
            compare_tagged_offsets()
            import checked_pointer_execution
            checked_pointer_execution.verify(sys.modules[__name__],sys.argv[2])
