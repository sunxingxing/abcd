# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Self-built statically linked calls. Compare return addresses as data too."""
from collections import Counter
from pathlib import Path
import json
import os
import re
import shutil
import signal
import struct
import subprocess
import sys
import tempfile

import elf_cli as cli
import authenticated_branch_execution
import link_execution
import pointer_execution


def link(name, program, *, big=False):
    cli.assemble(name, program, big=big)
    cli.call("aarch64-linux-gnu-ld", "-EB" if big else "-EL", "-static",
             "-Ttext=0x400000", "-o", name, name+".o")


def run_guest(name):
    return subprocess.check_output(["qemu-aarch64", name], cwd=cli.root)


def check_trace(path, start, sites, skipped, registers_snapshot):
    # Check each successor with the pre-branch register state, including BLR
    # reading its target before the architectural link register changes.
    states = [{key:int(value,16) for key,value in re.findall(
        r"\b(PC|X\d\d|SP)=([0-9a-fA-F]+)", "PC="+block)}
        for block in path.read_text().split("PC=")[1:]]
    counts = Counter(state["PC"] for state in states)
    assert all(counts[start+4*i]==0 for i in skipped)
    for pc,word in sites:
        assert counts[pc]==1, (path,pc,counts[pc])
        index = next(i for i,state in enumerate(states) if state["PC"]==pc)
        before,after = states[index:index+2]
        if len(registers_snapshot) == 8:
            # Every selected ADR(P) or literal result survives to the snapshot.
            reg = word & 31
            assert after["PC"]==pc+4 and after[f"X{reg:02}"]==registers_snapshot[reg]
            continue
        direct_call = word & 0xfc000000 == 0x94000000
        if direct_call:
            imm = word & 0x3ffffff
            target = pc + ((imm ^ 0x2000000) - 0x2000000)*4
        else:
            target = before[f"X{(word>>5)&31:02}"]
        call = direct_call or word & 0xfffffc1f == 0xd63f0000
        assert after["PC"]==target and after["SP"]==before["SP"]
        assert after["X30"]==(pc+4 if call else before["X30"])


def compare_linked(name, symbol, actual, big, sites, skipped=()):
    order = "be" if big else "le"
    emulator = "qemu-aarch64_be" if big else "qemu-aarch64"
    cpus = ["cortex-a53","max"]
    registers = 8 if symbol=="probe" else 6
    assert len(actual)==(64 if registers==8 else 176)
    entries = [line.split() for line in cli.call(
        "aarch64-linux-gnu-nm", "-S", "--defined-only", name).splitlines()]
    [(start, size)] = [(int(p[0],16), int(p[1],16)) for p in entries
                       if len(p)==4 and p[2:]==["T",symbol]]
    cli.call("aarch64-linux-gnu-objcopy", "-O", "binary", "-j", ".text", name, "linked.bin")
    text = (cli.root/"linked.bin").read_bytes()
    words = []
    for i,mask,opcode in sites:
        assert 0 <= 4*i <= size-4
        pc = start + 4*i
        word, = struct.unpack_from("<I",text,pc-0x400000)
        assert word & mask == opcode, (name,i,hex(word))
        words.append((pc,word))
    step = "-one-insn-per-tb" if "-one-insn-per-tb" in cli.call(emulator,"-help") else "-singlestep"
    for cpu in cpus:
        raw = subprocess.check_output([emulator,"-cpu",cpu,step,"-d","cpu","-D",name+".trace",name],
                                      cwd=cli.root)
        values = struct.unpack_from((">" if big else "<")+f"{registers}Q",raw)
        # Stack bytes are already in target order, only normalize registers.
        expected = struct.pack(f"<{registers}Q",*values) + raw[8*registers:]
        assert expected==actual,(name,order,cpu,actual.hex(),expected.hex())
        check_trace(cli.root/(name+".trace"), start, words, skipped, values)
    if os.environ.get("ABCD_ARM64_EVIDENCE"):
        fields = (["x0-x7","next_pc"] if registers==8 else
                  ["x0","x1","x2","x19","x29","x30","sp","stack128","next_pc"])
        runtime = dict(environment="linux-user",version=cli.call(emulator,"--version").splitlines()[0],
                       cpus=cpus,observed=fields)
        cli.write_evidence(name,order,[
            dict(word=word,probe=f"{symbol}+{pc-start}",executions=1,byte_order=order,
                 oracle="qemu",disabled=None,runtime=runtime) for pc,word in words])


def linked_orders():
    yield False
    if shutil.which("qemu-aarch64_be") or os.environ.get("ABCD_ARM64_EVIDENCE"):
        yield True


def scalar_tails():
    # Each terminal observes the current X0, not necessarily the incoming
    # argument. The state adapter must still preserve all other registers.
    functions = {
        "narrow": ("add w0,w0,w1\nret", (32,32,0), 32),
        "wide": ("add x0,x0,x2\nret", (64,0,64), 64),
        "constant": ("mov w0,#17\nret", (0,0,0), 32),
        "replace": ("add x0,x2,#3\nb narrow", (0,32,32), 32),
        "extend": ("add w0,w0,w1\nb wide", (32,32,64), 64),
        "choose": ("cbz w1,1f\nadd x0,x0,x2\nb narrow\n1: mov w0,#9\nb wide", (32,32,64), 64),
        "bypass": ("cbz w1,1f\nadd x0,x2,#1\nb narrow\n1: ret", (64,32,32), 64),
        "merge": ("cbz w1,1f\nadd x0,x0,x2\nb 2f\n1: sub x0,x0,x2\n"
                  "2: add x0,x0,#1\nb narrow", (32,32,32), 32),
        "repeat": ("and x0,x0,#7\n1: cbz w0,2f\nsub x0,x0,#1\nb 1b\n2: b wide",
                   (32,0,64), 64),
        "dispatch": ("cbz x2,1f\nb constant\n1: b narrow", (32,32,64), 32),
        "chain": ("add x0,x0,x1\nb choose", (32,32,64), 64),
        # The input mask is a callee fact, independent of its return width.
        "replace_high": ("bfi x0,x1,#32,#32\nret", (32,32,0), 64),
        "keep_top": ("bfi x0,x1,#32,#31\nret", (64,32,0), 64),
        "send_low": ("add x0,x0,x2\nb replace_high", (32,32,32), 64),
        "send_all": ("add x0,x0,x2\nb keep_top", (64,32,64), 64),
        "split_high": ("movk x0,#1,lsl #48\nmovk x0,#2,lsl #32\nb wide", (32,0,64), 64),
        "send_split": ("cbz w1,1f\nb send_low\n1: b split_high", (32,32,64), 64),
        "send_mixed": ("cbz w1,1f\nb send_low\n1: b send_all", (64,32,64), 64),
        # Only the result overwritten by a proven tail can be dropped.
        "discard": ("add x0,x0,x2\nb constant", (0,0,0), 32),
        "discard_flags": ("csel x0,x1,x2,ne\nb constant", (0,0,0), 32),
        "discard_chain": ("adc x0,x0,x2\nb discard_flags", (0,0,0), 32),
        "discard_join": ("cbz w1,1f\nadd x0,x0,x2\nb 2f\n1: adc x0,x2,x2\n"
                         "2: b constant", (0,32,0), 32),
        "discard_one": ("cbz w1,1f\ncsel x0,x0,x2,eq\nb constant\n1: b narrow", (32,32,0), 32),
        "used_before_tail": ("add x0,x0,x2\ncbz x0,1f\nb constant\n1: b narrow", (64,32,64), 32),
        "used_on_return": ("add x0,x0,x2\ncbz w1,1f\nb constant\n1: ret", (64,32,64), 64),
        "loop_control": ("and x0,x0,#7\n1: cbz w0,2f\nsub x0,x0,#1\nb 1b\n2: b constant",
                         (32,0,0), 32),
        "visible": ("add x1,x1,#1\nb narrow", None, 0),
        "visible_constant": ("add x1,x1,#1\nb constant", None, 0),
        "visible_flags": ("adds x0,x0,x2\nb constant", None, 0),
        "reads_flags": ("csel x0,x1,x2,ne\nb narrow", None, 0),
        "flagged": ("adds x0,x0,x2\nb narrow", None, 0),
    }
    values = (0, 1, 7, 0xffffffff, 0x100000000, 0x8123456700000001, 0xffffffffffffffff)
    vectors = [(a,b,c) for a in values for b in values for c in values]
    calls = [key for key, (_, widths, _) in functions.items() if widths is not None]
    size = len(vectors)*len(calls)*32
    setup = [".text", ".global _start", "_start:", "adr x20,output"]
    for key in calls:
        setup.extend(["adr x21,inputs", f"mov x22,#{len(vectors)}", "1:",
                      "ldp x0,x1,[x21],#16", "ldr x2,[x21],#8", "msr nzcv,x2",
                      f"bl {key}", "mrs x3,nzcv", "stp x0,x1,[x20],#16",
                      "stp x2,x3,[x20],#16", "subs x22,x22,#1", "b.ne 1b"])
    setup.extend(["mov x0,#1", "adr x1,output", f"ldr x2,={size}", "mov x8,#64",
                  "svc #0", "mov x0,#0", "mov x8,#93", "svc #0", ".ltorg",
                  ".balign 8", "inputs:"])
    setup.extend(f".quad {a},{b},{c}" for a,b,c in vectors)
    setup += [".bss", ".balign 16", "output:", f".skip {size}"]
    for order in (list(functions), list(reversed(functions))):
        name = "tails_" + order[0]
        link(name, "\n".join(setup)+"\n"+"".join(
            cli.function(key, functions[key][0]) for key in order))
        rows = cli.export(name, name+"-out")
        assert [row["symbol"] for row in rows] == order
        sources, ids = [], {}
        for row in rows:
            key = row["symbol"]
            _, widths, result = functions[key]
            if widths is None:
                assert "scalar_projection" not in row, row
                continue
            assert row.get("scalar_projection") == {
                "inputs": [{"register": i, "bits": width}
                           for i, width in enumerate(widths) if width],
                "result_register": 0, "result_bits": result}, row
            source = (cli.root/(name+"-out")/row["source"]).read_text()
            assert "s." not in source.partition("{")[2].split("void function_")[0], source
            sources.append(source)
            ids[key] = row["id"]
        code = """
#include <cstdio>
using u32=unsigned;
using u64=unsigned long long;
struct RegisterState { u64 x0,x1,x2; bool n,z,c,v; };
"""
        code += "\n".join(sources)
        code += "\nvoid (*run[])(RegisterState&)={" + ",".join(ids[key] for key in calls) + "};\n"
        code += "u64 values[]={" + ",".join(f"{v}ull" for v in values) + "};\n"
        code += """
int main() {
    for(auto fn:run) for(auto a:values) for(auto b:values) for(auto c:values) {
        const unsigned f=(c>>28)&15;
        RegisterState s{a,b,c,bool(f&8),bool(f&4),bool(f&2),bool(f&1)};
        fn(s);
        const u64 flags=(s.n*8+s.z*4+s.c*2+s.v);
        u64 out[]{s.x0,s.x1,s.x2,flags<<28};
        std::fwrite(out,8,4,stdout);
    }
}
"""
        (cli.root/"tails.cc").write_text(code)
        cli.call("ccache", sys.argv[2], "-std=c++20", "-O2", "-c", "tails.cc", "-o", "tails.o")
        cli.call(sys.argv[2], "tails.o", "-o", "tails-host")
        actual = subprocess.check_output([cli.root/"tails-host"], cwd=cli.root)
        assert len(actual) == size and actual == run_guest(name), order
    print("Scalar tail differential:", len(calls)*len(vectors)*2, "register snapshots")


def execute():
    # The top-level link is 0x400004. Inner links depend on layout and must
    # come from each BL's PC, including the backwards call to worker.
    start = """.text
.global _start
_start:
    b setup
finished:
    mov x9,sp
    cmp x9,x21
    b.ne fail
    adr x9,finished
    cmp x30,x9
    b.ne fail
    adr x9,results
    stp x0,x1,[x9]
    stp x2,x19,[x9,#16]
    stp x29,x30,[x9,#32]
    mov x0,#1
    mov x1,x9
    mov x2,#176
    mov x8,#64
    svc #0
    mov x0,#0
    b exit
fail:
    mov x0,#1
exit:
    mov x8,#93
    svc #0
setup:
    adr x21,stack_top
    mov sp,x21
    mov x0,#41
    mov x1,#1
    mov x2,#0
    mov x19,#19
    mov x29,#29
    adr x30,finished
    b outer
.bss
.balign 16
results:
    .skip 176
stack_top:
"""
    bodies = {
        "outer": """stp x29,x30,[sp,#-16]!
mov x29,sp
bl middle
cbz x0,1f
bl middle
1:
ldp x29,x30,[sp],#16
ret""",
        "worker": """str x19,[sp,#-16]!
mov x19,x30
add x2,x2,x19
add x0,x0,x1
cmp x0,#42
ldr x19,[sp],#16
ret""",
        "middle": """str x30,[sp,#-16]!
bl worker
csel x1,x0,x1,eq
ldr x30,[sp],#16
ret""",
    }
    # Both declaration orders exercise cold and previously summarized targets.
    recursive = {
        "outer": "str x30,[sp,#-16]!\nmov x0,#3\nbl middle\nldr x30,[sp],#16\nret",
        "middle": """cbz x0,1f
str x30,[sp,#-16]!
sub x0,x0,#1
bl worker
add x2,x2,#3
ldr x30,[sp],#16
1: ret""",
        "worker": "str x30,[sp,#-16]!\nbl middle\nadd x1,x1,#1\nldr x30,[sp],#16\nret",
    }
    extensions = ("uxtb","uxth","uxtw","uxtx","sxtb","sxth","sxtw","sxtx")
    for i, order in enumerate((list(bodies), list(reversed(bodies))) * 38):
        name = f"calls{i}"
        selected = bodies.copy()
        if i >= 74:
            # Two consumers of the same input require different widths.
            # Neither call consumes or overwrites the unrelated X2.
            selected["outer"] = ("str x30,[sp,#-16]!\norr x1,x1,#0x180000000\nmovz x2,#7\n"
                                 "bl middle\nbl worker\nadd x0,x0,x2\nmovz x1,#17\n"
                                 "movz x2,#19\nldr x30,[sp],#16\nret")
            selected["middle"] = "add w0,w0,w1\nret"
            selected["worker"] = "add x0,x0,x1\nret"
        elif i >= 72:
            # The worker reads only W1. Keep bit 32 live in the caller
            # and set bit 31 to distinguish zero and sign extension of W0.
            order = [key for key in order if key != "middle"]
            selected["outer"] = ("str x30,[sp,#-16]!\norr x1,x1,#0x180000000\nbl worker\n"
                                 "add x0,x0,x1\nmovz x1,#17\nldr x30,[sp],#16\nret")
            selected["worker"] = "add w0,w0,w1\nret"
        elif i >= 68:
            # A helper reference and a W write join in full-width storage.
            order = [key for key in order if key != "middle"]
            branch = "cbz" if i < 70 else "cbnz"
            selected["outer"] = ("str x30,[sp,#-16]!\n"
                                 f"{branch} x0,1f\nbl worker\nb 2f\n"
                                 "1: movz w1,#9\n2: add x0,x0,x1\nmovz x1,#17\n"
                                 "ldr x30,[sp],#16\nret")
            selected["worker"] = "orr x1,x1,#0x100000000\nadd x0,x0,x1\nret"
        elif i >= 64:
            # Both call outputs feed the sum. The later overwrite makes
            # the worker's X1 private, including when only W1 is consumed.
            order = [key for key in order if key != "middle"]
            reg = "x" if i < 66 else "w"
            selected["outer"] = ("str x30,[sp,#-16]!\nbl worker\n"
                                 f"add {reg}0,{reg}0,{reg}1\nmovz x1,#17\n"
                                 "ldr x30,[sp],#16\nret")
            selected["worker"] = "orr x1,x1,#0x100000000\nadd x0,x0,x1\nret"
        elif i >= 60:
            # The first return feeds only the next BL. Underflow gives
            # distinct high halves when the consumer changes width.
            src, dst = ("w", "x") if i < 62 else ("x", "w")
            selected["outer"] = "str x30,[sp,#-16]!\nbl middle\nbl worker\nldr x30,[sp],#16\nret"
            selected["middle"] = f"sub {src}0,{src}0,#42\nret"
            selected["worker"] = f"add {dst}0,{dst}0,#2\nret"
        elif i >= 58:
            # All eight inputs are replaced. Reverse the preparation order
            # and consume every updated register in the final sum.
            order = [key for key in order if key != "middle"]
            selected["outer"] = ("str x30,[sp,#-16]!\n" +
                                 "".join(f"mov x{r},#{r+1}\n" for r in reversed(range(8))) +
                                 "bl worker\nldr x30,[sp],#16\nret")
            selected["worker"] = ("".join(f"add x{r},x{r},#1\n" for r in range(1,8)) +
                                  "".join(f"add x0,x0,x{r}\n" for r in range(1,8)) + "ret")
        elif i >= 54:
            # Prepare both arguments locally. The worker replaces both
            # registers, so neither preparation needs a state write.
            order = [key for key in order if key != "middle"]
            src, dst = ("w", "x") if i < 56 else ("x", "w")
            selected["outer"] = ("str x30,[sp,#-16]!\n"
                                 f"sub {src}0,{src}0,#42\nsub {src}1,{src}1,#3\n"
                                 "bl worker\nldr x30,[sp],#16\nret")
            selected["worker"] = (f"add {dst}1,{dst}0,{dst}1\n"
                                  f"eor {dst}0,{dst}1,{dst}0\nret")
        elif i >= 36:
            # The worker consumes the old X1 and publishes its new value
            # through the tail wrapper to a caller with a saved link.
            selected["worker"] = "add x1,x0,x1\neor x0,x1,x0\nret"
            selected["middle"] = "b worker"
            setup = ""
            if i >= 52:
                # A full read precedes a W write to the same register.
                mask = "0x100000000" if i == 52 else "0x1ffffffff"
                setup = f"orr x1,x1,#{mask}\n"
                selected["middle"] = "add x0,x0,x1\nadd w1,w1,#1\nb worker"
            elif i >= 50:
                # X0 consumes the updated X1, which itself reads incoming X0.
                selected["middle"] = "add x1,x1,x0\nadd x0,x0,x1\nb worker"
            elif i >= 48:
                # Keep W0 identical and the upper half nonzero on both paths.
                # Only the predicate needs X0; both exits define W0.
                bit = 41 if i == 48 else 40
                setup = f"orr x0,x0,#{1 << bit}\n"
                selected["worker"] = ("tbnz x0,#40,1f\nadd x1,x1,#5\nadd w0,w0,w1\nret\n"
                                      "1: sub x1,x1,#3\nsub w0,w1,w0\nret")
            elif i >= 46:
                # Seed bit 32 in the caller. In the second order the low
                # word also wraps, so a widened increment would be visible.
                mask = "0x100000000" if i == 46 else "0x1ffffffff"
                setup = f"orr x1,x1,#{mask}\n"
                selected["middle"] = "add w1,w1,#1\nb worker"
            elif i >= 42:
                # One exit forwards X1, the other publishes the current value.
                prepare = "add x1,x1,#1\n" if i < 44 else ""
                branch = "cbnz" if i % 2 else "cbz"
                selected["middle"] = prepare + f"{branch} x0,1f\nb worker\n1: ret"
            elif i >= 38:
                # Prepare one argument at a time, in both declaration orders.
                reg = "x0" if i < 40 else "x1"
                selected["middle"] = f"add {reg},{reg},#1\nb worker"
            selected["outer"] = f"str x30,[sp,#-16]!\n{setup}bl middle\nldr x30,[sp],#16\nret"
        elif i >= 32:
            # A private join feeds the architectural argument. The call may
            # overwrite X0. Later private values must read the new X0.
            branch = "cbz" if i % 2 else "cbnz"
            selected["outer"] = (
                f"str x30,[sp,#-16]!\n{branch} x1,1f\nadd x0,x0,#1\nb 2f\n"
                "1: sub x0,x0,#1\n2: add x0,x0,#2\nbl middle\n"
                "add x0,x0,#7\nsub x0,x0,x1\nldr x30,[sp],#16\nret")
            if i >= 34:
                selected["middle"] = "add x0,x0,x1\nret"
        elif i >= 24:
            # The only mutable slot in the leaf is W0/X0. Forward through a
            # tail, with both declaration orders and three incoming edges.
            selected["worker"] = ("add w0,w0,w1\nret" if i < 30 else
                                  "smaddl x0,w0,w1,x0\nret")
            selected["middle"] = "b worker"
            site = "bl middle" if i < 26 else "adr x8,middle\nblr x8"
            selected["outer"] = ("str x30,[sp,#-16]!\n" + site +
                                 "\nldr x30,[sp],#16\nret") if i < 28 else "b middle"
        elif i >= 12:
            # The callee clobbers temporary addresses. Restore SP using
            # the preserved frame base, then recompute a fresh SP alias.
            allocate = "sub x8,sp,#32\nmov sp,x8" if i < 14 else "sub sp,x29,#32"
            restore = "mov sp,x29" if i < 14 else "sub x9,x29,#16\nadd sp,x9,#16"
            if i >= 16:
                extension = extensions[i-16]
                reg = "x8" if extension.endswith("x") else "w8"
                operand = f"{reg},{extension} #4"
                # Both operand signs produce a -32 byte adjustment. For
                # narrow unsigned forms leave nonzero discarded high bits.
                signed = extension.startswith("s")
                value = -2 if signed else (258 if extension=="uxtb" else 2)
                delta = "add" if signed else "sub"
                allocate = f"mov x8,#{value}\n{delta} x8,sp,{operand}\nmov sp,x8"
                restore = f"mov x8,#{value}\n{'sub' if signed else 'add'} sp,sp,{operand}"
            selected["outer"] = (bodies["outer"]
                .replace("mov x29,sp", "mov x29,sp\n"+allocate+"\nstr x0,[sp]")
                .replace("ldp x29,x30,[sp],#16",
                         "ldr x1,[sp]\n"+restore+"\nsub sp,x29,#16\n"
                         "add x8,sp,#16\nmov sp,x8\nldp x29,x30,[sp],#16"))
        elif i >= 4:
            selected = recursive.copy()
            if i >= 10:
                selected["worker"] = "add x1,x1,#1\nb middle"
            elif i >= 8:
                selected["worker"] = selected["worker"].replace("bl middle","adr x8,middle\nblr x8")
            elif i >= 6:
                selected["middle"] = selected["middle"].replace("bl worker","bl middle")
        elif i >= 2:
            # Two independent definitions agree at the merge. Read x30 as
            # the second target before BLR overwrites it with the return PC.
            selected["outer"] = selected["outer"].replace("bl middle", """cbz x1,2f
adr x8,middle
mov x9,x8
b 3f
2:
adrp x9,middle
add x9,x9,:lo12:middle
3:
blr x9""", 1).replace("bl middle", "adr x30,middle\nblr x30")
            # Each BR reveals more code, skipping invalid words. The last
            # destination contains a call that must enter the dependency index.
            selected["outer"] = """adr x8,5f
fmov d18,x8
fmov v8.d[1],x8
br x8
.inst 0xffffffff
5: adr x9,6f
br x9
.inst 0xffffffff
6:
""" + selected["outer"]
            selected["middle"] = selected["middle"].replace(
                "bl worker", "adr x10,worker+4\nsub x10,x10,#4\nmov x4,#3\n4: sub x4,x4,#1\ncbnz x4,4b\nblr x10")
            # Low D8 survives a nested call despite a temporary overwrite.
            selected["outer"] = selected["outer"].replace(
                "stp x29,x30,[sp,#-16]!", "stp x29,x30,[sp,#-16]!\nstr d8,[sp,#-16]!\nfmov d8,x0").replace(
                "ldp x29,x30,[sp],#16", "fmov x1,d8\nldr d8,[sp],#16\nldp x29,x30,[sp],#16")
            selected["worker"] = "stp d8,d9,[sp,#-16]!\nfmov d8,x2\n" + selected["worker"].replace(
                "ret", "ldp d8,d9,[sp],#16\nret")
        program = start+"".join(cli.function(k, selected[k]) for k in order)
        for big in linked_orders() if i in (0,2) else (False,):
            compare_layout(i, name, order, program, big)
    print("QEMU calls:", i+1, "layouts including extended stack offsets, rebased frames, direct, register, tail and recursive calls, registers and stack")


def compare_layout(i, name, order, program, big):
    link(name, program, big=big)
    output = name+("-be-out" if big else "-out")
    rows = cli.export(name, output)
    assert [r["symbol"] for r in rows] == order
    if i >= 74:
        caller = (cli.root/output/rows[order.index("outer")]["source"]).read_text()
        first = f"const u32 value4 = scalar_{order.index('middle')}(u32(s.x0), u32(value2));"
        second = f"const u64 value5 = scalar_{order.index('worker')}(u64(value4), value2);"
        assert (0 <= caller.find("const u64 value3 = 7ull;") < caller.find(first)
                < caller.find(second) < caller.find("s.x0 = value5 + value3;")), caller
        assert caller.count("s.x1") == 2 and caller.count("s.x2") == 1, caller
    elif i >= 72:
        row = rows[order.index("outer")]
        caller = (cli.root/output/row["source"]).read_text()
        prepared = "const u64 value2 = s.x1 | "
        call = f"const u32 value3 = scalar_{order.index('worker')}(u32(s.x0), u32(value2));"
        assert (0 <= caller.find(prepared) < caller.find(f"s.x30 = {row['va'] + 12}ull;")
                < caller.find(call) < caller.find("s.x0 = u64(value3) + value2;")
                < caller.find("s.x1 = 17ull;")), caller
        assert caller.count("s.x1") == 2, caller
    elif i >= 68:
        row = rows[order.index("outer")]
        caller = (cli.root/output/row["source"]).read_text()
        call = f"compute_{order.index('worker')}(s.x0, s.x1, value10);"
        assert 0 <= caller.find("u64 value10;") < caller.find(call), caller
        assert "value10 = u32(9u);" in caller and "s.x0 = s.x0 + value10;" in caller, caller
    elif i >= 64:
        assert all("scalar_projection" not in row for row in rows), rows
        row = rows[order.index("outer")]
        caller = (cli.root/output/row["source"]).read_text()
        # The reference output follows the six instruction-based names.
        call = f"const u64 value2 = compute_{order.index('worker')}(s.x0, s.x1, value7);"
        use = ("s.x0 = value2 + value7;" if i < 66 else
               "s.x0 = u32(u32(value2) + u32(value7));")
        assert 0 <= caller.find("u64 value7;") < caller.find(call) < caller.find(use), caller
        assert 0 <= caller.find(f"s.x30 = {row['va'] + 8}ull;") < caller.find(call), caller
        assert caller.find(use) < caller.find("s.x1 = 17ull;"), caller
        assert caller.count("s.x1") == 2, caller
    elif i >= 60:
        row = rows[order.index("outer")]
        assert "scalar_projection" not in row, row
        caller = (cli.root/output/row["source"]).read_text()
        src, dst = ("u32", "u64") if i < 62 else ("u64", "u32")
        arg = "u32(s.x0)" if src == "u32" else "s.x0"
        first = f"const {src} value2 = scalar_{order.index('middle')}({arg});"
        second = f"s.x0 = scalar_{order.index('worker')}({dst}(value2));"
        link1 = f"s.x30 = {row['va'] + 8}ull;"
        link2 = f"s.x30 = {row['va'] + 12}ull;"
        assert (0 <= caller.find(link1) < caller.find(first)
                < caller.find(link2) < caller.find(second)), caller
        assert caller.count("s.x0 =") == 1, caller
    elif i >= 58:
        caller = (cli.root/output/rows[order.index("outer")]["source"]).read_text()
        args = [f"value{9-r}" for r in range(8)] + [f"s.x{r}" for r in range(1,8)]
        call = f"s.x0 = compute_{order.index('worker')}({', '.join(args)});"
        assert call in caller and not re.search(r"s\.x[0-7] =", caller.partition(call)[0]), caller
    elif i >= 54:
        assert all("scalar_projection" not in row for row in rows), rows
        caller = (cli.root/output/rows[order.index("outer")]["source"]).read_text()
        worker = "compute_" + str(order.index("worker"))
        src, dst = ("u32", "u64") if i < 56 else ("u64", "u32")
        first = f"const {src} value2 = "
        second = f"const {src} value3 = "
        call = f"s.x0 = {worker}({dst}(value2), {dst}(value3), s.x1);"
        assert 0 <= caller.find(first) < caller.find(second) < caller.find("s.x30 = ") < caller.find(call), caller
        assert not re.search(r"s\.x[01] =", caller.partition(call)[0]), caller
    elif i >= 36:
        assert all("scalar_projection" not in row for row in rows), rows
        sources = {r["symbol"]: (cli.root/output/r["source"]).read_text() for r in rows}
        worker = "compute_" + str(order.index("worker"))
        middle = "compute_" + str(order.index("middle"))
        narrow_arg = 46 <= i < 48
        middle_arg = "u32(s.x1)" if narrow_arg else "s.x1"
        result = "u32" if 48 <= i < 50 else "u64"
        for key, helper in (("worker", worker), ("middle", middle)):
            text = sources[key]
            width = "u32" if key == "middle" and narrow_arg else "u64"
            arg = middle_arg if key == "middle" else "s.x1"
            signature = f"{result} {helper}(u64 input0, {width} input1, u64& output1) {{"
            assert signature in text, text
            assert f"s.x0 = {helper}(s.x0, {arg}, s.x1);" in text, text
        wrapper = sources["middle"]
        if i >= 50:
            if i >= 52:
                first = "const u64 result = input0 + input1;"
                second = "const u64 local1 = u32(u32(input1) + 1u);"
            else:
                first = "const u64 local1 = input1 + input0;"
                second = "const u64 result = input0 + local1;"
            tail = f"return {worker}(result, local1, output1);"
            assert 0 <= wrapper.find(first) < wrapper.find(second) < wrapper.find(tail), wrapper
        elif 40 <= i < 44 or narrow_arg:
            # Preparing X1 leaves X0 untouched, including on the bypass.
            init = ("const u32 local1 = input1 + 1u;" if narrow_arg else
                    "const u64 local1 = input1 + 1ull;")
            arg1 = "u64(local1)" if narrow_arg else "local1"
            tail = f"return {worker}(input0, {arg1}, output1);"
            assert 0 <= wrapper.find(init) < wrapper.find(tail), wrapper
            assert not re.search(r"\bu(?:32|64) result\b", wrapper), wrapper
        else:
            arg0 = "result" if 38 <= i < 40 else "input0"
            assert f"return {worker}({arg0}, input1, output1);" in wrapper, wrapper
        if 42 <= i < 46:
            source = "local1" if i < 44 else "input1"
            assert re.search(rf"output1 = {source};\s*return input0;", wrapper), wrapper
        caller = sources["outer"]
        if 46 <= i < 50:
            # The caller prepares a high bit in the replaced argument.
            before, args = (("s.x1", "s.x0, u32(value2)") if narrow_arg else
                            ("s.x0", "value2, s.x1"))
            assert f"const u64 value2 = {before} | " in caller, caller
            assert f"s.x0 = {middle}({args}, s.x1);" in caller, caller
        elif 52 <= i < 54:
            assert "const u64 value2 = s.x1 | " in caller, caller
            assert f"s.x0 = {middle}(s.x0, value2, s.x1);" in caller, caller
        else:
            assert f"s.x0 = {middle}(s.x0, s.x1, s.x1);" in caller, caller
    elif i >= 32:
        row = rows[order.index("outer")]
        assert "scalar_projection" not in row
        text = (cli.root/output/row["source"]).read_text()
        assert text.count("value3 = ") == 2, text
        if i >= 34:
            prepared = "const u64 value6 = value3 + 2ull;"
            call = f"const u64 value7 = scalar_{order.index('middle')}(value6, s.x1);"
            assert text.count("s.x0 =") == 1, text
            assert (text.index(prepared) < text.index("s.x30 = ") < text.index(call)
                    < text.index("value8 = value7 + 7ull;") < text.index("s.x0 = value8 - s.x1;")), text
        else:
            prepared = "s.x0 = value3 + 2ull;"
            assert "s.x0 = scalar_" not in text, text
            assert (text.index(prepared) < text.index("s.x30 = ")
                    < text.index("value8 = s.x0 + 7ull;") < text.index("s.x0 = value8 - s.x1;")), text
    elif i >= 24:
        width = 32 if i < 30 else 64
        scalar = {"inputs": [{"register": 0, "bits": width},
                             {"register": 1, "bits": 32}],
                  "result_register": 0, "result_bits": width}
        for row in rows:
            symbol = row["symbol"]
            text = (cli.root/output/row["source"]).read_text()
            if symbol == "outer" and i < 28:
                assert "scalar_projection" not in row
                assert "s.x30 = " in text
                target = order.index("middle")
                assert f"s.x0 = scalar_{target}(u32(s.x0), u32(s.x1));" in text, text
            else:
                assert row.get("scalar_projection") == scalar, row
                assert f"(u{width} input0, u32 input1)" in text, text
                if symbol != "worker":
                    target = order.index("worker" if symbol == "middle" else "middle")
                    assert f"return scalar_{target}(input0, input1);" in text, text
    elif 4 <= i < 12:
        assert all("scalar_projection" not in row for row in rows)
    code = (Path(__file__).parent/"memory_state.inc").read_text()
    code += """
void sub_flags(RegisterState& s, u64 a, u64 b) {
    u64 value = a-b;
    s.n = value >> 63;
    s.z = value == 0;
    s.c = a >= b;
    s.v = ((a^b) & (a^value)) >> 63;
}
"""
    code += "\n".join((cli.root/output/r["source"]).read_text() for r in rows)
    outer = next(r["id"] for r in rows if r["symbol"] == "outer")
    code += """
int main() {
    RegisterState s;
    s.x0=41; s.x1=1; s.x30=0x400004;
    """+outer+"""(s);
    if (s.sp!=128) return 1;
    u64 regs[]{s.x0,s.x1,s.x2,s.x19,s.x29,s.x30};
    std::fwrite(regs, sizeof(regs), 1, stdout);
    std::fwrite(s.memory.data(), 1, s.memory.size(), stdout);
}
"""
    (cli.root/"host.cc").write_text(code)
    cli.call("ccache",sys.argv[2],"-std=c++20","-O2","-c","host.cc","-o","host.o")
    cli.call(sys.argv[2],"host.o","-o","host")
    actual = subprocess.check_output([cli.root/"host"],cwd=cli.root)
    if i == 0:
        compare_linked(name, "outer", actual, big, [(2, 0xfc000000, 0x94000000),
                                       (6, 0xffffffff, 0xd65f03c0)])
    elif i == 2:
        # BR skips invalid words. X1 is nonzero so the ADRP arm is dead.
        compare_linked(name, "outer", actual, big, [(3, 0xffffffff, 0xd61f0100),
                                       (6, 0xffffffff, 0xd61f0120),
                                       (18, 0xffffffff, 0xd63f0120),
                                       (21, 0xffffffff, 0xd63f03c0)],
                      skipped=(4, 7, 16, 17))
    else:
        assert len(actual)==176 and actual==run_guest(name), (name,order)
        if i >= 74:
            assert struct.unpack_from("<QQQ", actual) == (0x200000032, 17, 19), (name,order)
        elif i >= 72:
            assert struct.unpack_from("<QQ", actual) == (0x20000002b, 17), (name,order)
        elif i >= 68:
            expected = 0x20000002b if i < 70 else 50
            assert struct.unpack_from("<QQ", actual) == (expected, 17), (name,order)
        elif i >= 64:
            # X1 contributes bit 32 twice to the wide sum, then becomes 17.
            expected = 0x20000002b if i < 66 else 43
            assert struct.unpack_from("<QQ", actual) == (expected, 17), (name,order)
        elif i >= 60:
            expected = 0x100000001 if i < 62 else 1
            assert struct.unpack_from("<QQ", actual) == (expected, 1), (name,order)
        elif i >= 58:
            assert struct.unpack_from("<QQQ", actual) == (43, 3, 4), (name,order)
        elif i >= 54:
            # 41 - 42 and 1 - 3 wrap at the caller width. Only the
            # X-register worker preserves the carry into bit 32.
            expected = (0x100000002, 0x1fffffffd) if i < 56 else (2, 0xfffffffd)
            assert struct.unpack_from("<QQ", actual) == expected, (name,order)
        elif i >= 52:
            entry = 0x100000001 if i == 52 else 0x1ffffffff
            prepared = entry + 41
            written = prepared + ((entry + 1) & 0xffffffff)
            assert struct.unpack_from("<QQ", actual) == (written ^ prepared, written), (name,order)
        elif i >= 50:
            # Worker receives (83, 42), writes X1 = 125 and X0 = 125 XOR 83.
            assert struct.unpack_from("<QQ", actual) == (46, 125), (name,order)
        elif i >= 48:
            # On the taken path X1 wraps to -2 and W0 zero-extends -43.
            expected = (47, 6) if i == 48 else (0xffffffd5, 0xfffffffffffffffe)
            assert struct.unpack_from("<QQ", actual) == expected, (name,order)
        elif i >= 46:
            # The full-width worker receives zero-extended 2 or 0.
            expected = (2, 43) if i == 46 else (0, 41)
            assert struct.unpack_from("<QQ", actual) == expected, (name,order)
        elif i >= 42:
            expected = ((2, 43), (41, 2), (3, 42), (41, 1))[i - 42]
            assert struct.unpack_from("<QQ", actual) == expected, (name,order)
        elif i >= 36:
            # Both preparations produce X1 = 43. XOR with the worker's
            # incoming X0 distinguishes (42, 1) from (41, 2).
            expected = ((3, 42), (1, 43), (2, 43))[(i - 36) // 2]
            assert struct.unpack_from("<QQ", actual) == expected, (name,order)


def relative_order(big):
    # First instruction at page end. Only the second ADRP uses the next page.
    start = """.text
.global _start
_start:
    bl probe
    adr x8,results
    stp x0,x1,[x8]
    stp x2,x3,[x8,#16]
    stp x4,x5,[x8,#32]
    stp x6,x7,[x8,#48]
    mov x1,x8
    mov x0,#1
    mov x2,#64
    mov x8,#64
    svc #0
    mov x0,#0
    mov x8,#93
    svc #0
.bss
.balign 16
results: .skip 64
.text
.org 128
before: .word 0x81234567
.org 4092
"""
    probe = """adrp x0,after
adrp x1,before
adr x2,before+1
adr x3,after+3
ldr w4,before
ldrsw x5,before
ldr x6,after
adr x7,.
ldr xzr,after
ret"""
    link("pc", start+cli.function("probe", probe)+".org 8200\nafter: .quad 0xfedcba9876543210\n", big=big)
    folder = "pc-be-out" if big else "pc-out"
    [row] = cli.export("pc", folder)
    assert row["va"] == 0x400ffc
    host = """
#include <cstdio>
#include <cstdlib>
using u32 = unsigned;
using u64 = unsigned long long;
struct RegisterState {
    u64 x0=0,x1=0,x2=0,x3=0,x4=~0ull,x5=0,x6=0,x7=0;
    unsigned loads=0;
    template<int bits> u64 load_le(u64 address,bool stack,bool tag){
        if(stack || tag) std::abort();
        ++loads;
        if(bits==32 && address==0x400080) return 0x81234567u;
        if(bits==64 && address==0x402008) return 0xfedcba9876543210ull;
        std::abort();
    }
};
"""
    if big:
        host = host.replace("load_le", "load_be")
    host += (cli.root/folder/row["source"]).read_text()
    host += """
int main(){
    RegisterState s;
    function_0(s);
    if(s.loads!=4) return 1;
    u64 values[]{s.x0,s.x1,s.x2,s.x3,s.x4,s.x5,s.x6,s.x7};
    return std::fwrite(values,8,8,stdout)!=8;
}
"""
    (cli.root/"pc.cc").write_text(host)
    cli.call("ccache",sys.argv[2],"-std=c++20","-O2","-c","pc.cc","-o","pc-host.o")
    cli.call(sys.argv[2],"pc-host.o","-o","pc-host")
    actual = subprocess.check_output([cli.root/"pc-host"],cwd=cli.root)
    # X0..X7 each hold their original result through return. The discarded
    # load to XZR contributes to the effect count only.
    compare_linked("pc", "probe", actual, big, [
        (0, 0x9f00001f, 0x90000000), (1, 0x9f00001f, 0x90000001),
        (2, 0x9f00001f, 0x10000002), (3, 0x9f00001f, 0x10000003),
        (4, 0xff00001f, 0x18000004), (5, 0xff00001f, 0x98000005),
        (6, 0xff00001f, 0x58000006), (7, 0x9f00001f, 0x10000007)])


def relative_addresses():
    for big in linked_orders():
        relative_order(big)
    cli.assemble("relative",cli.function("unknown_pc","adr x0,.\nret")+
                 cli.function("unknown_literal","ldr x1,.\nret")+
                 cli.function("unreachable","ret\nadr x0,."))
    a,b,c = cli.export("relative.o","relative-out")
    for i,row in enumerate((a,b,c)):
        source = (cli.root/"relative-out"/row["source"]).read_text()
        assert ("function_address(" in source) == (i < 2)
        if i < 2:
            assert f"function_address({i})" in source
    print("PC differential: page crossing, signed offsets, four memory effects")


def relocatable(cross_section, tail=False, register_jump=False):
    # Bind a local BL either in the assembler or through a CALL26 relocation.
    # The raw ADRP encodes a zero page displacement without a linker fixup.
    program = """.text
.global _start
_start:
    bl outer
    sub sp,sp,#32
    stp x0,x1,[sp]
    stp x2,x3,[sp,#16]
    mov x1,sp
    mov x0,#1
    mov x2,#32
    mov x8,#64
    svc #0
    mov x0,#0
    mov x8,#93
    svc #0
.org 4088
.type outer,%function
outer:
    str x30,[sp,#-16]!
    adr x0,.Ldata
    .inst 0x90000001
    ldr x2,.Ldata
    bl inner
    ldr x30,[sp],#16
    ret
.size outer,.-outer
.type inner,%function
inner:
    mov x3,x30
    ret
.size inner,.-inner
.Ldata:
    .quad 0xdeadbeefabcdef12
"""
    output = "cross-out" if cross_section else "movable-out"
    if tail:
        output = "tail-" + output
        program = program.replace("    bl inner\n    ldr x30,[sp],#16\n    ret",
                                  "    ldr x30,[sp],#16\n    b inner\n    nop")
    if register_jump:
        output = "br-" + output
        program = program.replace("    b inner\n    nop", "    adr x3,inner\n    br x3")
    if cross_section:
        program = program.replace(".type inner", 'nop\nnop\n.section .text.worker,"ax"\n.org 16\n.type inner')
        program = program.replace(".Ldata:", ".text\n.Ldata:")
    cli.assemble("movable",program)
    rows = cli.export("movable.o",output)
    assert [r["symbol"] for r in rows] == ["outer","inner"]
    host = """
#include <cstdio>
#include <cstdlib>
using u64 = unsigned long long;
struct RegisterState {
    u64 x0=0,x1=0,x2=0,x3=0,x30=30,sp=128,slot=0,start=0;
    u64 function_address(unsigned id) const {
        if(id>1) std::abort();
        return id ? start+60 : start;
    }
    void require_direct_jump(u64 address,u64 target) const {
        if(address!=start+20 || target!=start+60) std::abort();
    }
    void require_direct_call(u64 address,u64 target) const {
        if(address!=start+16 || target!=start+60) std::abort();
    }
    template<unsigned bits> void store_le(u64 address,u64 value,bool stack,bool tag) {
        if(bits!=64 || address!=112 || !stack || !tag) std::abort();
        slot=value;
    }
    template<unsigned bits> u64 load_le(u64 address,bool stack,bool tag) {
        if(bits!=64) std::abort();
        if(stack && tag && address==112) return slot;
        if(!stack && !tag && address==start+36) return 0xdeadbeefabcdef12ull;
        std::abort();
    }
};
"""
    recovered = "\n".join((cli.root/output/r["source"]).read_text() for r in rows)
    assert ("s.require_direct_call(" in recovered) == (cross_section and not tail)
    assert ("s.require_direct_jump(" in recovered) == (cross_section and tail)
    assert ("return function_1(s);" in recovered) == tail
    host += recovered
    host += """
int main(int argc,char** argv){
    RegisterState s;
    s.start=std::strtoull(argv[1],nullptr,10);
    s.x30=s.start-4088+4;
    function_0(s);
    if(s.sp!=128 || s.x30!=s.start-4088+4) return 1;
    u64 results[]{s.x0,s.x1,s.x2,s.x3};
    return std::fwrite(results,8,4,stdout)!=4;
}
"""
    (cli.root/"movable.cc").write_text(host)
    cli.call("ccache",sys.argv[2],"-std=c++20","-O2","-c","movable.cc","-o","movable-host.o")
    cli.call(sys.argv[2],"movable-host.o","-o","movable-host")
    for base in (0x400000,0x500080):
        cli.call("aarch64-linux-gnu-ld","-static",f"-Ttext={base:#x}","-o","movable","movable.o")
        expected = subprocess.check_output(["qemu-aarch64","movable"],cwd=cli.root)
        actual = subprocess.check_output([cli.root/"movable-host",str(base+4088)],cwd=cli.root)
        assert len(expected)==32 and actual==expected,(base,expected.hex(),actual.hex())
        if tail:
            linked = f"{output}-{base}"
            outer = next(r for r in cli.export("movable",linked) if r["symbol"]=="outer")
            source = (cli.root/linked/outer["source"]).read_text()
            assert "return function_1(s);" in source and "require_direct_jump" not in source
    if tail:
        print(f"Tail transfer differential: two linked layouts, cross_section={cross_section}, BR={register_jump}")
        return
    if cross_section:
        print("Local CALL26 differential: two linked layouts")
        return
    # Matching offsets in another section cannot supply an absent destination.
    cli.assemble("domains",""".section .text.a,"ax"
.type from_a,%function
from_a:
    str x30,[sp,#-16]!
    .inst 0x94000003
    ldr x30,[sp],#16
    ret
.size from_a,.-from_a
.section .text.b,"ax"
.org 16
.type only_b,%function
only_b:
    ret
.size only_b,.-only_b
""")
    a,b = cli.export("domains.o","domains-out",3)
    assert a["refused"]=="unresolved_call_target" and "source" in b
    cli.assemble("symbolic", cli.function("index","sub sp,sp,#16\nmov x2,#0\nadr x2,.\nldr x1,[sp,x2]\nadd sp,sp,#16\nret")+
                 cli.function("external","adrp x0,missing\nret")+
                 cli.function("protected","adr x19,.\nret"))
    rows = cli.export("symbolic.o","symbolic-out",3)
    assert [row["refused"] for row in rows] == [
        "unproven_stack_index", "unresolved_relocation", "preserved_register_modified"]
    print("Relocatable PC and call differential: two load addresses, isolated sections")


def without_sections(raw, order):
    image = bytearray(raw)
    struct.pack_into(order + "Q", image, 40, 0)
    struct.pack_into(order + "HHH", image, 58, 0, 0, 0)
    return image


def pie_entry_ranges(big):
    order = ">" if big else "<"
    prefix = "seed-pie-be" if big else "seed-pie-le"
    (cli.root/"entry.S").write_text(""".text
.global _start
.type _start,%function
_start:
str x30,[sp,#-16]!
adr x0,helper
bl helper
ldr x30,[sp],#16
ret
.size _start,.-_start
.balign 32
.type helper,%function
helper:
mov x1,x30
ret
.size helper,.-helper
.data
.balign 8
.quad helper
""")
    cli.call("ccache","aarch64-linux-gnu-gcc","-mbig-endian" if big else "-mlittle-endian",
             "-c","entry.S","-o","entry.o")
    for mode,flags in (("interp",["--hash-style=gnu"]),
                       ("static",["--no-dynamic-linker","--hash-style=gnu"]),
                       ("both",["--hash-style=both"]),("sysv",["--hash-style=sysv"])):
        name = prefix+"-"+mode
        link = ["aarch64-linux-gnu-ld","-EB" if big else "-EL","-pie",*flags,
                "--no-eh-frame-hdr","--no-relax","-o",name,"entry.o"]
        cli.call(*link)
        rows = cli.export(name,name+"-symbols")
        expected = [(cli.root/(name+"-symbols")/r["source"]).read_bytes() for r in rows]
        assert b"s.function_address(0)" in expected[0]
        cli.call(*link,"-s")
        raw = (cli.root/name).read_bytes()
        def get(fmt,at):
            return struct.unpack_from(order+fmt,raw,at)[0]
        ph = get("Q",32)
        headers = range(ph,ph+56*get("H",56),56)
        dynamic = next(p for p in headers if get("I",p)==2)
        start = get("Q",dynamic+8)
        tags = {get("Q",p):p+8 for p in range(start,start+get("Q",dynamic+32),16)}
        assert get("Q",tags[0x6ffffffb]) & 0x08000000
        for suffix,image in (("-sections",raw),("-bare",without_sections(raw,order))):
            (cli.root/name).write_bytes(image)
            rows = cli.export(name,name+suffix)
            assert [(r["size"],r["evidence"]) for r in rows]==[(20,"entry"),(8,"direct_call")],rows
            assert [(cli.root/(name+suffix)/r["source"]).read_bytes() for r in rows]==expected
            changed = bytearray(image)
            struct.pack_into(order+"Q",changed,tags[0x6ffffffb],0)
            (cli.root/name).write_bytes(changed)
            assert not cli.export(name,name+suffix+"-not-pie",3)
        rela = get("Q",tags[7])
        load = next(p for p in headers if get("I",p)==1 and
                    get("Q",p+16)<=rela<get("Q",p+16)+get("Q",p+32))
        reloc = get("Q",load+8)+rela-get("Q",load+16)
        sh = get("Q",40)
        symbols = next(p for p in range(sh,sh+64*get("H",60),64) if get("I",p+4)==11)
        # A local prefix past the last entry is a malformed section, distinct
        # from a short but internally consistent table below the hash lower bound.
        malformed = bytearray(raw)
        struct.pack_into(order+"I", malformed, symbols+44, get("Q",symbols+32)//24+1)
        (cli.root/name).write_bytes(malformed)
        error = json.loads(cli.call(cli.cli, "d", "--json", name, "-o", name+"-invalid-prefix",
                                    "--require-complete", code=1))
        assert error["error"] == "symbol_table", error
        for tag,at,value in (("bad-symbols",tags[6],get("Q",tags[6])+24),
                             ("short-symbols",symbols+32,get("Q",symbols+32)-24),
                             ("write-code",reloc,get("Q",24))):
            changed = bytearray(raw)
            struct.pack_into(order+"Q",changed,at,value)
            if tag == "short-symbols":
                struct.pack_into(order+"I", changed, symbols+44, min(get("I",symbols+44),value//24))
                if 4 not in tags:
                    # GNU ld can emit empty buckets with symoffset=1 even
                    # when .dynsym contains additional local section symbols.
                    # Make the lower bound explicit before dropping one local.
                    gnu = next(p for p in range(sh,sh+64*get("H",60),64)
                               if get("I",p+4)==0x6ffffff6)
                    count = get("Q",symbols+32)//24
                    assert count == get("I",symbols+44)
                    control = bytearray(raw)
                    struct.pack_into(order+"I", control, get("Q",gnu+24)+4, count)
                    (cli.root/name).write_bytes(control)
                    assert len(cli.export(name,name+"-explicit-bound")) == 2
                    struct.pack_into(order+"I", changed, get("Q",gnu+24)+4, count)
            (cli.root/name).write_bytes(changed)
            assert not cli.export(name,name+"-"+tag,3)
    print("PIE entry differential:",prefix,"interpreter, sectionless, rebasing and relocation checks")


def tail_entry_ranges(big):
    prefix = "tails-be" if big else "tails-le"
    order = ">" if big else "<"
    def function(name, body):
        return f".balign 32\n.type {name},%function\n{name}:\n{body}\n.size {name},.-{name}\n"
    def caller(body):
        return "str x30,[sp,#-16]!\n"+body+"\nldr x30,[sp],#16\nret"
    def build(tag,program,valid=True):
        name = prefix+"-"+tag
        (cli.root/"tails.S").write_text(".text\n.global _start\n"+program)
        cli.call("ccache","aarch64-linux-gnu-gcc","-mbig-endian" if big else "-mlittle-endian",
                 "-c","tails.S","-o","tails.o")
        link = ["aarch64-linux-gnu-ld","-EB" if big else "-EL","--no-eh-frame-hdr","-o",name,"tails.o"]
        if valid:
            cli.call(*link)
            rows = cli.export(name,name+"-symbols")
            expected = [(r["va"],r["size"],(cli.root/(name+"-symbols")/r["source"]).read_bytes()) for r in rows]
            shared_id = next(r["id"] for r in rows if r["symbol"] == "shared")
            target = shared_id.replace("function_", "scalar_")
            tail = f"s.x0 = {target}(s.x0);\n    return;".encode()
            by_symbol = {r["symbol"]: text for r, (_, _, text) in zip(rows, expected)}
            assert f"return {target}(result);".encode() in by_symbol["left"], expected
            # BR and the caller that saves LR both retain their state adapter.
            assert tail in by_symbol["right" if "right" in by_symbol else "_start"], expected
        cli.call(*link,"-s")
        raw = (cli.root/name).read_bytes()
        for suffix,image in (("-sections",raw),("-bare",without_sections(raw,order))):
            (cli.root/name).write_bytes(image)
            if not valid:
                assert not cli.export(name,name+suffix,3)
                continue
            rows = cli.export(name,name+suffix)
            actual = [(r["va"],r["size"],(cli.root/(name+suffix)/r["source"]).read_bytes()) for r in rows]
            assert actual==expected,(actual,expected)

    shared = function("shared","add x0,x0,#3\nret")
    witness = function("witness",caller("bl shared"))
    left = function("left","add x0,x0,#1\nb shared")
    right = function("right","adr x9,shared\nbr x9")
    for tag,sequence in (("early","bl left\nbl right\nbl witness"),
                         ("late","bl witness\nbl left\nbl right")):
        root = function("_start",caller(sequence))
        build(tag,root+witness+left+right+shared)
    build("backward",shared+left+right+witness+root)
    build("interior",shared+left.replace("b shared","b shared+4")+right+witness+root,False)
    build("orphan",function("_start","b ghost")+function("ghost",caller("bl ghost")),False)
    build("same",function("_start","str x30,[sp,#-16]!\nbl shared\nbl left\nldr x30,[sp],#16\nb shared")+shared+left)
    print("Tail entry differential:",prefix,"early, late, backward, same caller and rejected evidence")


def register_entry_ranges(big):
    prefix = "reg-entry-be" if big else "reg-entry-le"
    program = """.text
.global _start
.type _start,%function
_start:
str x30,[sp,#-16]!
adr x9,helper
{transfer}
ldr x30,[sp],#16
ret
.size _start,.-_start
.balign 64
.type helper,%function
helper:
add x0,x0,#5
ret
.size helper,.-helper
"""
    split = """cbz x0,1f
adr x8,3f
2: nop
br x8
1: adr x8,OTHER
adr x10,2b
br x10
3: blr x9"""
    # One newly discovered run enters two interior points of the same
    # previously visited block, in descending physical order.
    cuts = """cbz x0,1f
adr x8,4f
2: nop
3: nop
br x8
1: adr x8,OTHER
adr x10,5f
br x10
5: cbz x1,3b
b 2b
4: blr x9"""
    cases = [
        ("cuts",cuts.replace("OTHER","4f"),"register_call"),
        ("cuts-conflict",cuts.replace("OTHER","2b"),None),
        ("jump","adr x8,1f\nbr x8\n1: bl helper","direct_call"),
        ("chain","adr x8,1f\nbr x8\n1: adr x8,2f\nbr x8\n2: blr x9","register_call"),
        ("split",split.replace("OTHER","3f"),"register_call"),
        ("conflict",split.replace("OTHER","2b"),None),
        ("lost","adr x8,1f\n2: br x8\n1: mov x8,x0\ncbnz x1,2b\nblr x9",None),
        ("jump-cycle","adr x8,1f\n1: br x8",None),
        ("jump-gap","adr x8,1f\nbr x8\nnop\n1: bl helper","direct_call"),
        ("runs","b 1f\n.quad 0xffffffffffffffff\n1: adr x8,2f\nbr x8\n.fill 5,4,-1\n2: bl helper","direct_call"),
        ("enters-gap","b 1f\n.quad 0xffffffffffffffff\n1: b 1b-4",None),
        ("jump-bad","adr x8,1f\nbr x8\n1: .inst 0xffffffff",None),
        ("jump-unknown","br x0",None),
        ("jump-escape","adr x8,_start+4096\nbr x8",None),
        ("join","cbz x0,1f\nadr x9,helper\n1: blr x9","register_call"),
        ("scaled","adr x9,helper-8\nmov x10,#2\nadd x9,x9,x10,lsl #2\nblr x9","register_call"),
        ("signed","adr x9,helper+8\nmov w10,#255\nadd x9,x9,w10,sxtb #3\nblr x9","register_call"),
        ("arithmetic","adr x9,helper+4\nmov x10,#-8\nadd x9,x9,x10,asr #1\nblr x9","register_call"),
        ("zero-extract","extr x9,x0,x9,#0\nblr x9","register_call"),
        ("unknown-extract","extr x9,x0,x9,#1\nblr x9",None),
        ("shift-pair","mov x10,#65\nlsl x9,x9,x10\nlsr x9,x9,x10\nblr x9","register_call"),
        ("product-accumulate","mov x10,#3\nmov x11,#5\nmadd x9,x10,x11,x9\nsub x9,x9,#15\nblr x9","register_call"),
        ("product-widen","mov w10,#-1\nmov w11,#7\nsmsubl x9,w10,w11,x9\nsub x9,x9,#7\nblr x9","register_call"),
        ("product-high","mov x10,#-1\nsmulh x11,x10,x9\nadd x9,x9,x11\nadd x9,x9,#1\nblr x9","register_call"),
        # The low word followed by the high word must match one X update,
        # even when the ELF stores data in big-endian order.
        ("checksum", """.arch_extension crc
mov x10,#1
movk x10,#0x8000,lsl #48
crc32cx w11,wzr,x10
crc32cw w12,wzr,w10
lsr x10,x10,#32
crc32cw w12,w12,w10
sub w11,w11,w12
add x9,x9,x11
blr x9""","register_call"),
        ("checksum-unknown",".arch_extension crc\ncrc32x w10,wzr,x0\nadd x9,x9,x10\nblr x9",None),
        ("product-unknown","mov x10,#1\nmadd x9,x9,x10,x0\nblr x9",None),
        ("unknown-shift","lsl x9,x9,x0\nblr x9",None),
        ("unknown-add","add x9,x9,x0\nblr x9",None),
        ("copy","mov x10,x9\nblr x10","register_call"),
        ("mixed","blr x9\nbl helper","direct_call"),
        ("disagree","cbz x0,1f\nadr x9,helper+4\n1: blr x9",None),
        ("withdraw","1: cbz x0,2f\nadr x9,helper+4\nb 1b\n2: blr x9",None),
        ("clobber","bl helper\nblr x9",None),
        ("inside","adr x9,_start+8\nblr x9",None),
        ("outside","adr x9,_start+4096\nblr x9",None),
        ("unaligned","add x9,x9,#1\nblr x9",None),
    ]
    for tag,transfer,evidence in cases:
        profile = "arm64+crc" if tag.startswith("checksum") else None
        path = prefix+"-"+tag
        (cli.root/"reg.S").write_text(program.format(transfer=transfer))
        cli.call("ccache","aarch64-linux-gnu-gcc","-mbig-endian" if big else "-mlittle-endian",
                 "-c","reg.S","-o","reg.o")
        link = ["aarch64-linux-gnu-ld","-EB" if big else "-EL","--no-eh-frame-hdr","-o",path,"reg.o"]
        if evidence:
            cli.call(*link)
            rows = cli.export(path,path+"-full",profile=profile)
            expected = [(cli.root/(path+"-full")/r["source"]).read_bytes() for r in rows]
        cli.call(*link,"-s")
        if not evidence:
            assert not cli.export(path,path+"-out",3,profile=profile)
            continue
        rows = cli.export(path,path+"-out",profile=profile)
        assert [r["evidence"] for r in rows]==["entry",evidence],rows
        assert [(cli.root/(path+"-out")/r["source"]).read_bytes() for r in rows]==expected
    print("Register entry differential:",prefix,"joins, clobbers, backedges and ownership")


def execution_windows(big):
    order = ">" if big else "<"
    name = "windows-be" if big else "windows-le"
    (cli.root/"windows.ld").write_text("""ENTRY(_start)
PHDRS {
  low PT_LOAD FLAGS(5);
  main PT_LOAD FLAGS(5);
  high PT_LOAD FLAGS(5);
}
SECTIONS {
  .low 0x400000 : { *(.low) } :low
  .main 0x440000 : { *(.main) } :main
  .high 0x480000 : { *(.high) } :high
}
""")
    (cli.root/"windows.S").write_text(""".section .main,"ax"
.global _start
.type _start,%function
_start:
str x30,[sp,#-16]!
bl lower
adr x9,upper
blr x9
bl other
ldr x30,[sp],#16
ret
.size _start,.-_start
.global probe
probe:
mov x0,#40
bl _start
sub sp,sp,#32
stp x0,x1,[sp]
stp x2,x30,[sp,#16]
mov x0,#1
mov x1,sp
mov x2,#32
mov x8,#64
svc #0
mov x0,#0
mov x8,#93
svc #0
.section .high,"ax"
.type upper,%function
upper:
add x0,x0,#1
b lower
.size upper,.-upper
.type other,%function
other:
mov x1,x30
ret
.size other,.-other
.section .low,"ax"
.type lower,%function
lower:
mov x2,x30
ret
.size lower,.-lower
""")
    cli.call("ccache","aarch64-linux-gnu-gcc","-mbig-endian" if big else "-mlittle-endian",
             "-c","windows.S","-o","windows.o")
    link = ["aarch64-linux-gnu-ld","-EB" if big else "-EL","-T","windows.ld","-o",name,"windows.o"]
    cli.call(*link)
    rows = cli.export(name,name+"-symbols")
    expected = [(r["va"],r["size"],(cli.root/(name+"-symbols")/r["source"]).read_bytes()) for r in rows]
    assert [r[0] for r in expected]==[0x400000,0x440000,0x480000,0x480008]
    assert b"return function_0(s);" in expected[2][2]
    cli.call(*link,"-s")
    raw = (cli.root/name).read_bytes()
    def get(fmt,at):
        return struct.unpack_from(order+fmt,raw,at)[0]
    ph = get("Q",32)
    assert get("H",56)==3
    upper = ph+112
    assert get("Q",upper+16)==0x480000
    for suffix,image in (("-sections",raw),("-bare",without_sections(raw,order))):
        (cli.root/name).write_bytes(image)
        rows = cli.export(name,name+suffix)
        assert [r["evidence"] for r in rows]==["direct_call","entry","register_call","direct_call"]
        actual = [(r["va"],r["size"],(cli.root/(name+suffix)/r["source"]).read_bytes()) for r in rows]
        assert actual==expected
        for tag,fmt,pos,value in (("data","I",upper+4,4),("writable","I",upper+4,7),
                                  ("partial","Q",upper+32,8),("hole","Q",upper+16,0x490000)):
            changed = bytearray(image)
            struct.pack_into(order+fmt,changed,pos,value)
            (cli.root/name).write_bytes(changed)
            assert not cli.export(name,name+suffix+"-"+tag,3)
    if not big:
        # The untyped harness is outside the closure rooted at _start.
        cli.call(*link,"-e","probe")
        guest = subprocess.check_output(["qemu-aarch64",name],cwd=cli.root)
        host = """#include <cstdio>
#include <cstdlib>
using u64=unsigned long long;
struct RegisterState {
  u64 x0=40,x1=0,x2=0,x9=0,x30=0x440024,sp=16,slot=0;
  template<unsigned bits> void store_le(u64 a,u64 v,bool stack,bool tag){
    if(bits!=64 || a || !stack || !tag) std::abort();
    slot=v;
  }
  template<unsigned bits> u64 load_le(u64 a,bool stack,bool tag){
    if(bits!=64 || a || !stack || !tag) std::abort();
    return slot;
  }
};
"""+ "\n".join(text.decode() for _,_,text in actual)+"""
int main(){
  RegisterState s;
  function_1(s);
  u64 values[]={s.x0,s.x1,s.x2,s.x30};
  return s.sp!=16 || std::fwrite(values,8,4,stdout)!=4;
}
"""
        (cli.root/"windows.cc").write_text(host)
        cli.call("ccache",sys.argv[2],"-std=c++20","-O2","-c","windows.cc","-o","windows-host.o")
        cli.call(sys.argv[2],"windows-host.o","-o","windows-host")
        assert guest==subprocess.check_output([cli.root/"windows-host"],cwd=cli.root)
        assert struct.unpack("<4Q",guest)==(41,0x440014,0x440010,0x440024)
    sh = get("Q",40)
    high = next(i for i in range(sh,sh+64*get("H",60),64) if get("Q",i+16)==0x480000)
    changed = bytearray(raw)
    struct.pack_into(order+"Q",changed,high+24,get("Q",ph+8))
    (cli.root/name).write_bytes(changed)
    assert not cli.export(name,name+"-mismatch",3)
    print("Execution windows:",name,"three segments, direct, register, tail and invalid mappings")


def sparse_offsets(big):
    prefix = "sparse-be" if big else "sparse-le"
    gap = 1024*1024
    for tag,body in (("valid","ret"),("bad","sub sp,sp,#16\nret")):
        name = prefix+"-"+tag
        (cli.root/"runs.S").write_text(
            f".text\n.global _start\n_start:\nb 1f\n.space {gap},255\n1: {body}\n")
        cli.call("ccache","aarch64-linux-gnu-gcc","-mbig-endian" if big else "-mlittle-endian",
                 "-c","runs.S","-o","runs.o")
        cli.call("aarch64-linux-gnu-ld","-EB" if big else "-EL","--no-eh-frame-hdr","-o",name,"runs.o","-s")
        [row] = cli.export(name,name+"-out",0 if tag=="valid" else 3)
        if tag=="valid":
            assert row["size"]==gap+8 and row["instructions"]==2,row
        else:
            assert row["refused"]=="unbalanced_stack" and row["byte_offset"]==gap+8,row
    print("Sparse offsets:",prefix,"1 MiB gap, reachable count and physical diagnostic")


def entry_ranges(big):
    order = ">" if big else "<"
    prefix = "entry-be" if big else "entry-le"
    program = """.text
.type helper,%function
helper:
cbz x0,done
add x0,x0,#1
done:
ret
.size helper,.-helper
.balign 64
.global _start
.type _start,%function
_start:
str x30,[sp,#-16]!
bl helper
ldr x30,[sp],#16
ret
.size _start,.-_start
"""
    for tag,text in (("intact",program),("interior",program.replace("bl helper","bl _start+8")),
                     ("gap",program.replace("cbz x0,done","b done")),
                     ("indirect",program.replace("bl helper","blr x0")),
                     ("cycle",program.replace("cbz x0,done","b helper")),
                     ("outside",program.replace("bl helper","bl _start+4096"))):
        (cli.root/"seed.S").write_text(text)
        cli.call("ccache","aarch64-linux-gnu-gcc","-mbig-endian" if big else "-mlittle-endian",
                 "-c","seed.S","-o","seed.o")
        path = prefix+"-"+tag
        link = ["aarch64-linux-gnu-ld","-EB" if big else "-EL","--no-eh-frame-hdr","-o",path,"seed.o"]
        if tag in ("intact","gap"):
            cli.call(*link)
            rows = cli.export(path,path+"-symbols")
            expected = [(cli.root/(path+"-symbols")/r["source"]).read_bytes() for r in rows]
        cli.call(*link,"-s")
        raw = (cli.root/path).read_bytes()
        for suffix,data in (("-sections",raw),("-bare",without_sections(raw,order))):
            (cli.root/path).write_bytes(data)
            if tag not in ("intact","gap"):
                assert not cli.export(path,path+suffix,3)
                continue
            rows = cli.export(path,path+suffix)
            assert [(r["size"],r["evidence"]) for r in rows]==[(12,"direct_call"),(16,"entry")],rows
            assert rows[0]["instructions"]==(2 if tag=="gap" else 3)
            assert [(cli.root/(path+suffix)/r["source"]).read_bytes() for r in rows]==expected
    print("Entry range differential:",prefix,"backward call, branch, sectionless and invalid closures")


def cleanup_execution(big):
    prefix = "resume-be" if big else "resume-le"
    program = """.text
.global _start
.type _start,%function
_start:
.cfi_startproc
.cfi_personality 0x1b,__gxx_personality_v0
.cfi_lsda 0x1b,.Ltable
str x30,[sp,#-16]!
.cfi_def_cfa_offset 16
.cfi_offset 30,-16
bl worker
ldr x30,[sp],#16
ret
.Lcleanup:
add x2,x0,x1
str x2,[sp,#8]
bl _Unwind_Resume
.cfi_endproc
.size _start,.-_start
.type worker,%function
worker:
ldr x0,[x0]
ret
.size worker,.-worker
.type __gxx_personality_v0,%function
__gxx_personality_v0:
ret
.size __gxx_personality_v0,.-__gxx_personality_v0
.type _Unwind_Resume,%function
_Unwind_Resume:
ret
.size _Unwind_Resume,.-_Unwind_Resume
.section .gcc_except_table,"a",%progbits
.Ltable:
.byte 255,255,1,4,4,4,16,0
"""
    outcomes = refusals = 0
    def export(name, source, failure=None, failure_pc=4, profile=None):
        nonlocal refusals
        path = prefix+"-"+name
        (cli.root/"pad.S").write_text(source)
        cli.call("ccache","aarch64-linux-gnu-gcc","-mbig-endian" if big else "-mlittle-endian",
                 "-c","pad.S","-o","pad.o")
        cli.call("aarch64-linux-gnu-ld","-EB" if big else "-EL","--eh-frame-hdr",
                 "-o",path,"pad.o")
        rows = cli.export(path,path+"-out",3 if failure else 0,profile=profile)
        assert rows[0]["symbol"] == "_start" and rows[0].get("refused") == failure, rows
        if failure:
            assert "source" not in rows[0] and rows[0]["byte_offset"] == failure_pc, rows
            refusals += 1
            return rows
        return rows, "\n".join((cli.root/(path+"-out")/r["source"]).read_text() for r in rows)
    rows, body = export("simple",program)
    assert rows[0]["instructions"] == 7 and rows[0]["cleanup_calls"] == 1
    assert rows[0]["unwind_contract"] == "phase2_resume_v1"
    assert all("unwind_contract" not in r for r in rows[1:])
    shared = program.replace("bl worker", "bl worker\nbl worker").replace(
        "4,4,16,0", "4,8,20,0")
    entries, text = export("shared",shared)
    assert entries[0]["instructions"] == 8 and entries[0]["cleanup_calls"] == 2
    assert text.count("s.enter_cleanup(") == 1 and text.count("throw;") == 1
    assert text.count("catch (const RegisterState::Unwind&") == 2
    # The test host supplies the installed phase-two context. The ELF
    # symbols are relocation anchors only and never run on the host.
    host = """
#include <cassert>
using u64 = unsigned long long;
using u32 = unsigned;
struct Fault {};
struct WrongBinding {};
struct RegisterState {
    struct Unwind { u64 object,selector; };
    u64 x0=64,x1=0,x2=0,x3=0,x4=0,x19=99,x29=88,x30=55,sp=128,slot=0,fp_slot=0;
    unsigned mode=0,step=0,saves=0;
    bool z=false;
    const Unwind* original=nullptr;
    template<unsigned bits> void store_le(u64 address,u64 value,bool stack,bool tag) {
        assert(bits==64);
        if (step==2 && FP && EXPECTED==88) assert(!stack && tag && address==120);
        else assert(stack);
        if (!step) {
            assert(address==(FP ? 96 : 112) && tag && value==55);
            slot=value;
            step=1;
        } else if (FP && step==1) {
            assert(address==104 && value==88 && !tag);
            fp_slot=value;
        } else {
            assert(step==2 && address==120 && tag==bool(INDEXED || !stack));
            if (value==99) { assert(SAVES && !saves); ++saves; return; }
            assert(value==EXPECTED && saves==SAVES && hints==HINT_COUNT);
            if(mode==4) throw Fault{};
            step=3;
        }
    }
    struct Pair {
        u64 values[2];
        u64 operator[](unsigned i) const { assert(i<2); return values[i]; }
    };
    template<unsigned bits> Pair load_pair_le(u64 address,bool stack,bool tag) {
        assert(bits==64 && stack && !tag && address==112 && step==2 && saves==1);
        return {{slot,99}};
    }
    template<unsigned bits> u64 load_le(u64 address,bool stack,bool tag) {
        if (step==2 && !stack) {
            assert(bits==64 && FP && address==104 && tag);
            return fp_slot;
        }
        if (step==2 && stack) {
            assert(bits==64 && !FP && tag==bool(READ_INDEXED));
            if (saves) { assert(address==120); return 99; }
            assert(address==112);
            return slot;
        }
        assert(bits==64 && (tag || (FP && stack && address==104)) && step==1);
        if(stack) {
            if (FP && address==104) return fp_slot;
            assert(address==(FP ? 96 : 112));
            return slot;
        }
        if (SECOND && x30==START+8 && (mode==0 || mode==5)) {
            assert(address==64);
            return 64;
        }
        assert(address==64 && x30==START+(SECOND && (mode==0 || mode==5) ? 12 : (FP ? 16 : 8)));
        if(mode==2) throw Fault{};
        if(mode) throw Unwind{101,mode==5 ? 0ull : 3ull};
        return 77;
    }
    unsigned hints=0;
    void consumption_of_speculative_data_barrier() {
        assert(step==2 && hints==0 && z);
        ++hints;
    }
    void data_gathering_hint() {
        assert(step==2 && hints==1 && z);
        ++hints;
    }
    void yield_hint() { assert(step==2 && hints==2 && z); ++hints; }
    void send_event() { assert(step==2 && hints==3 && z); ++hints; }
    void send_local_event() { assert(step==2 && hints==4 && z); ++hints; }
    void enter_cleanup(const Unwind& token,u64 landing,u64 destination) {
        assert(step==1 && sp==(FP ? 96 : 112) && destination==RESUME);
        assert(!FP || (x29==112 && fp_slot==88));
        assert(landing==START+(SECOND ? (mode==5 ? SECOND : 20) : (FP ? 28 : 16)));
        if(mode==3) throw WrongBinding{};
        original=&token;
        step=2;
    }
    void prepare_resume(const Unwind& token,u64 destination) {
        assert(step==3 && &token==original && x0==101 && x1==token.selector && x2==EXPECTED);
        assert(x30==START+LINK && destination==RESUME && slot==55 && sp==(FP ? 96 : 112));
        step=4;
    }
};
void sub_flags(RegisterState& s,u64 left,u64 right) { s.z=left==right; }
"""
    if big:
        host = host.replace("_le(", "_be(")
    driver = """
int main() {
    for (unsigned mode=0;mode<MODES;++mode) {
        RegisterState state;
        state.mode=mode;
        try {
            function_0(state);
            assert(mode==0 && state.step==1 && state.sp==128 && state.x30==55 && state.x29==88 && state.x0==77);
        } catch(const RegisterState::Unwind& ex) {
            assert((mode==1 || mode==5) && state.step==4 && state.original==&ex);
        } catch(const Fault&) {
            assert((mode==2 && state.step==1) || (mode==4 && state.step==2));
        } catch(const WrongBinding&) {
            assert(mode==3 && state.step==1);
        }
    }
}
"""
    def execute(entries, code, link, modes=6, expected="(mode==5 ? 109ull : 104ull)", second=0, saves=0, fp=False, indexed=False, read_indexed=False, hints=0):
        nonlocal outcomes
        source = (host.replace("START",str(entries[0]["va"])).replace("RESUME",str(entries[3]["va"]))
                  .replace("EXPECTED",expected).replace("LINK",link).replace("SECOND",str(second))
                  .replace("SAVES",str(saves)).replace("FP",str(int(fp)))
                  .replace("HINT_COUNT",str(hints))
                  .replace("READ_INDEXED",str(int(read_indexed)))
                  .replace("INDEXED",str(int(indexed))))
        (cli.root/"pad.cc").write_text(source + code + driver.replace("MODES",str(modes)))
        cli.call("ccache",sys.argv[2],"-std=c++20","-O2","-c","pad.cc","-o","pad-host.o")
        cli.call(sys.argv[2],"pad-host.o","-o","pad-host")
        cli.call("./pad-host")
        outcomes += modes
    execute(rows,body,"28",5)
    # A stack compare defines NZCV even though Rd discards the result.
    cmp_sp = program.replace("add x2,x0,x1",
        "cmp sp,#112\nb.eq 1f\nmov x2,#99\nb 2f\n1: mov x2,#104\n2:")
    entries,code = export("stack_compare",cmp_sp)
    execute(entries,code,"44",expected="104ull")
    entries,code = export("landing_hints",cmp_sp.replace("b.eq 1f","hint #20\nhint #6\nyield\nsev\nsevl\nb.eq 1f"))
    assert code.count("s.consumption_of_speculative_data_barrier();")==1,code
    assert code.count("s.data_gathering_hint();")==1,code
    for name in ("yield_hint", "send_event", "send_local_event"):
        assert code.count(f"s.{name}();")==1,code
    execute(entries,code,"64",expected="104ull",hints=5)
    export("stack_unknown_rhs",cmp_sp.replace("cmp sp,#112","cmp sp,x9"),
           "unmodeled_exception_cleanup")
    # Landing flags are unknown. A compare branch reads only its explicit
    # operands, each of which must be defined along every incoming edge.
    compare = ".arch armv9.6-a\n"+program.replace("add x2,x0,x1",
        "cbeq x1,xzr,1f\nmov x2,#104\nb 2f\n1: mov x2,#109\n2:")
    entries,code = export("compare_branch",compare,profile="arm64+cmpbr")
    execute(entries,code,"40")
    for name,operands in [("left","x9,xzr"),("right","x1,x9")]:
        export("compare_missing_"+name,compare.replace("x1,xzr",operands),
               "unmodeled_exception_cleanup",profile="arm64+cmpbr")
    # Action offsets are one-based; each signed link is relative to
    # the link field itself. Type entries grow back from the type base.
    def action_program(actions, sites=(4,4,16,1), slots=None, encoding=0x9b):
        payload = [1,len(sites),*sites,*actions]
        if slots is None:
            header = [255,255]
        else:
            payload += [0]*slots
            assert len(payload)<128
            header = [255,encoding,len(payload)]
        return program.replace("255,255,1,4,4,4,16,0",",".join(map(str,header+payload)))
    clean = action_program([0,1,0,0])
    entries,code = export("linked_cleanup",clean)
    assert code==body
    execute(entries,code,"28",5)
    # First record is a handler followed by a cleanup. A call pointing
    # only at its cached suffix must still recover as pure cleanup.
    _,code = export("cached_suffix",action_program([1,1,0,0],(0,4,16,1,4,4,16,3),4))
    assert code==body
    _,code = export("reverse_chain",action_program([0,0,0,125],(4,4,16,3)))
    assert code==body
    handler = "unmodeled_exception_handler"
    matched = action_program([0,1,1,0],slots=4)
    rows = export("mixed_handler",matched,handler)
    assert rows[0]["landing_offset"]==16 and rows[0]["unconditional_selector"]==1,rows
    assert rows[0]["exception_actions"]==[{"kind":"cleanup","selector":0},
                                         {"kind":"catch_all","selector":1}],rows
    # Link against a self-built address anchor. Its identity is deliberately
    # opaque: the first action might match, so the catch-all is conditional.
    for encoding,width,kind,key in [(0,8,"type","type_va"),(0x1b,4,"type","type_va"),
                                     (0x9b,4,"type_slot","slot_va")]:
        pointer = ".xword worker" if width==8 else ".word worker - ."
        table = f"255,{encoding},{10+2*width},1,4,4,4,16,1,1,1,2,0\n.zero {width}\n"+pointer
        rows = export(f"typed_{encoding}",program.replace("255,255,1,4,4,4,16,0",table),handler)
        assert "unconditional_selector" not in rows[0],rows
        assert rows[0]["exception_actions"]==[{"kind":kind,key:rows[1]["va"],"selector":1},
                                              {"kind":"catch_all","selector":2}],rows
    export("handler_no_throw",matched.replace("ldr x0,[x0]","add x0,x0,#1"))
    export("handler_abs",action_program([1,0],slots=8,encoding=0),handler)
    rows = export("back_handler",action_program([1,0,0,125],(4,4,16,3),4,0x1b),handler)
    assert [a["kind"] for a in rows[0]["exception_actions"]]==["cleanup","catch_all"],rows
    for name,source in [
            ("cycle_action",action_program([0,1,0,125])),
            ("self_action",action_program([0,127])),
            ("past_action",action_program([0,1])),
            ("before_action",action_program([0,126])),
            ("inside_action",action_program([0,0,0,0],(0,4,16,1,4,4,16,2))),
            ("late_overlap",action_program([0,0,0,0],(0,4,16,2,4,4,16,1))),
            ("bad_signed",action_program([128]*9+[1,0])),
            ("min_signed",action_program([0]+[128]*9+[127])),
            ("negative_filter",action_program([127,0])),
            ("no_types",action_program([1,0])),
            ("short_types",action_program([2,0],slots=4)),
            ("late_types",action_program([1,0,0,0],(0,4,16,3,4,4,16,1),2)),
            ("no_pad",action_program([0,0],(4,4,0,1)))]:
        export(name,source,"unverified_exception_table")
    # X29 is sixteen bytes above the current SP. The saved X29 is
    # the caller's register, not the current frame address.
    framed = (program.replace("str x30,[sp,#-16]!", "str x30,[sp,#-32]!\nstr x29,[sp,#8]\nadd x29,sp,#16")
              .replace(".cfi_def_cfa_offset 16\n.cfi_offset 30,-16",
                       ".cfi_def_cfa 29,16\n.cfi_offset 30,-32\n.cfi_offset 29,-24")
              .replace("ldr x30,[sp],#16","ldr x29,[sp,#8]\nldr x30,[sp],#32")
              .replace("str x2,[sp,#8]","str x2,[sp,#24]").replace("4,4,16,0","12,4,28,0"))
    entries,code = export("frame_pointer",framed)
    execute(entries,code,"40",expected="(mode==5 ? 101ull : 104ull)",fp=True)
    for name,definition in [("constant","mov x29,#112"),("wrong_depth","mov x29,sp")]:
        export(name,framed.replace("add x29,sp,#16",definition),"unverified_unwind_frame",12)
    for name,other in [("same_origin","add x29,sp,#16"),("mixed_origin","mov x29,sp")]:
        joined = framed.replace("bl worker","cbz x0,1f\n"+other+"\n1: bl worker").replace("12,4,28,0","20,4,36,0")
        export(name,joined,None if name=="same_origin" else "unverified_unwind_frame",20)
    indirect = framed.replace("bl worker","adr x9,worker\nblr x9").replace("12,4,28,0","16,4,32,0")
    export("sealed_frame",indirect)
    # The two calls use SP rules. Only the shared landing requires X29.
    # Access saved X29 through a proven frame base. A general-base memory
    # access retains its tag check even when it aliases a private slot.
    by_frame = (framed.replace(".cfi_def_cfa 29,16",".cfi_def_cfa 31,32")
                .replace("add x2,x0,x1","ldur x2,[x29,#-8]")
                .replace("str x2,[sp,#24]","str x2,[x29,#8]"))
    for name,source,link in [
            ("frame_base",by_frame,"40"),
            ("frame_index",by_frame.replace("ldur x2,[x29,#-8]",
                                            "mov x2,#-8\nldr x2,[x29,x2]"),"44")]:
        entries,code = export(name,source)
        execute(entries,code,link,expected="88ull",fp=True)
    # Different registers and definitions can name the same private
    # address. The landing SP is 32 bytes below the entry SP.
    def derived(base):
        return (by_frame.replace("ldur x2,[x29,#-8]",base+"\nldr x2,[x3]")
                .replace("str x2,[x29,#8]","str x2,[x3,#16]"))
    join = "cbz x1,1f\nsub x3,x29,#8\nb 2f\n1: add x3,sp,#8\n2: nop"
    for name,base in [
            ("landing_offset","mov w3,#1\nadd x3,sp,w3,uxtb #3"),
            ("landing_sp","add x3,sp,#8"),
            ("landing_copy","mov x4,x29\nsub x3,x4,#8"),
            ("landing_phi",join),
            ("landing_loop","add x3,sp,#8\nmov x4,x1\n1: cbz x4,2f\nmov x4,#0\nb 1b\n2: nop")]:
        entries,code = export(name,derived(base))
        execute(entries,code,str(40+4*len(base.splitlines())),expected="88ull",fp=True)
    for name,base in [
            ("landing_mixed",join.replace("sp,#8","sp,#16")),
            ("landing_late_loss","add x3,sp,#8\n1: cbz x1,2f\nmov x3,x0\nb 1b\n2: nop"),
            ("landing_truncated","add x3,sp,#8\nmov w3,w3"),
            ("landing_unavailable_index","add x3,sp,x9"),
            ("landing_literal","mov x3,#104"),
            ("landing_stale","add x3,sp,#8\nldr x3,[x3]"),
            ("landing_missing","cbz x1,1f\nadd x3,sp,#8\n1: nop"),
            ("landing_unknown","add x3,x29,x1")]:
        export(name,derived(base),"unmodeled_exception_cleanup",12)
    for name,old,new in [
            ("frame_missing_origin","add x29,sp,#16","mov x29,#112"),
            ("frame_unknown_slot","ldur x2,[x29,#-8]","ldr x2,[x29]"),
            ("frame_unknown_index","ldur x2,[x29,#-8]","ldr x2,[x29,x1]"),
            ("frame_escape_store","str x2,[x29,#8]","str x2,[x29,#16]"),
            ("frame_writeback","str x2,[x29,#8]","str x2,[x29,#8]!"),
            ("frame_clobber","str x2,[x29,#8]","stur x2,[x29,#-16]")]:
        export(name,by_frame.replace(old,new),"unmodeled_exception_cleanup",12)
    shared_frame = by_frame.replace("bl worker","bl worker\nnop\nbl worker").replace(
        "12,4,28,0","12,12,36,0")
    export("shared_frame_load",shared_frame)
    export("diverging_frame_load",shared_frame.replace("nop","mov x29,sp"),
           "unmodeled_exception_cleanup",12)
    # The first callee preserves the origin, but an intervening write
    # must withdraw the shared proof even when both call rows are valid.
    multi = (framed.replace(".cfi_def_cfa 29,16",".cfi_def_cfa 31,32")
             .replace(".Lcleanup:",".Lcleanup:\n.cfi_def_cfa 29,16")
             .replace("bl worker","bl worker\nnop\nbl worker")
             .replace("12,4,28,0","12,12,36,0"))
    entries,code = export("shared_origin",multi)
    assert entries[0]["cleanup_calls"]==2 and code.count("s.enter_cleanup(")==1,code
    export("lost_origin",multi.replace("nop","mov x29,sp"),"unmodeled_exception_cleanup",12)
    # Flags are unavailable on landing until a definition on every path.
    export("pad_flags",program.replace("add x2,x0,x1","msr nzcv,x1\nmrs x2,nzcv"))
    export("lost_pad_flags",program.replace("add x2,x0,x1","cbz x0,1f\nmsr nzcv,x1\n1: mrs x2,nzcv"),
           "unmodeled_exception_cleanup")
    export("unknown_pad_flags",program.replace("add x2,x0,x1","msr nzcv,x9\nmrs x2,nzcv"),
           "unmodeled_exception_cleanup")
    # A real saved-register rule can be introduced and retired inside
    # the cleanup. A contradictory row is harmless only if unreachable.
    save = "str x19,[sp,#8]\n.cfi_offset 19,-8\nadd x2,x0,x1\n.cfi_restore 19"
    entries,code = export("saved_row",program.replace("add x2,x0,x1",save))
    execute(entries,code,"32",expected="(mode==5 ? 101ull : 104ull)",saves=1)
    hole = ".cfi_def_cfa_offset 32\nnop\n.cfi_def_cfa_offset 16\n1: add x2,x0,x1"
    entries,code = export("skip_row",program.replace("add x2,x0,x1","b 1f\n"+hole))
    execute(entries,code,"36",expected="(mode==5 ? 101ull : 104ull)")
    export("reachable_row",program.replace("add x2,x0,x1","cbz x1,1f\n"+hole),
           "unmodeled_exception_cleanup")
    export("unsaved_row",program.replace("add x2,x0,x1",save.replace("str x19,[sp,#8]","nop")),
           "unmodeled_exception_cleanup")
    # No normal-return facts may seed the exceptional entry. Read the
    # index before a destructive multiply and require a private frame slot.
    def indexed_pad(prefix, address="x3"):
        return program.replace("str x2,[sp,#8]",prefix+f"\nstr x2,[sp,{address}]")
    for name,ops,address,link in [
            ("indexed_product","mov x3,#4\nmov x4,#2\nmul x3,x3,x4","x3","40"),
            ("indexed_shift","mov w3,#1","w3,uxtw #3","32"),
            ("indexed_phi","cbz x1,1f\nmov x3,#8\nb 2f\n1: mov x3,#8\n2:","x3","44"),
            ("indexed_loop","mov x3,#8\nmov x4,x1\n1: cbz x4,2f\nsub x4,x4,#1\nb 1b\n2:","x3","48")]:
        entries,code = export(name,indexed_pad(ops,address))
        execute(entries,code,link,expected="(mode==5 ? 101ull : 104ull)",indexed=True)
    for name,ops in [
            ("incoming_index","nop"),
            ("unknown_index","mov x3,x1"),
            ("stale_index","mov x3,#8\ncbz x1,1f\nmov x3,#0\n1:"),
            ("loop_index","mov x3,#8\n1: cbz x1,2f\nsub x3,x3,#8\nb 1b\n2:"),
            ("outside_index","mov x3,#16"),
            ("negative_index","mov x3,#-8"),
            ("link_index","mov x3,#0")]:
        export(name,indexed_pad(ops),"unmodeled_exception_cleanup")
    # Use a fixed address so an unknown index cannot mask a missing
    # implicit read, a third operand or a flag definition on only one arm.
    for name,ops in [
            ("undefined_accumulator","madd x2,x0,x1,x4"),
            ("undefined_merge","movk x2,#8"),
            ("undefined_carry","adc x2,x0,x1"),
            ("undefined_select","cbz x1,1f\ncmp x0,#0\n1: csel x2,x0,x1,eq"),
            ("undefined_field","bfi x2,x1,#8,#8")]:
        export(name,program.replace("add x2,x0,x1",ops),"unmodeled_exception_cleanup")
    for name,ops in [
            ("defined_accumulator","mov x4,#1\nmadd x2,x0,x1,x4"),
            ("defined_merge","mov x2,x0\nmovk x2,#8"),
            ("defined_carry","cmp x0,x1\nadc x2,x0,x1"),
            ("defined_select","cmp x0,#0\ncsel x2,x0,x1,eq"),
            ("defined_field","mov x2,x0\nbfi x2,x1,#8,#8")]:
        export(name,program.replace("add x2,x0,x1",ops))
    # Read the normal frame snapshot or a slot defined by the cleanup.
    # The store and resume must still observe the original exception.
    for name,ops,link,expected,saves,tag in [
            ("read_link","ldr x3,[sp]\nadd x2,x0,x3","32","156ull",0,False),
            ("read_local","str x19,[sp,#8]\nmov x3,#8\nldr x3,[sp,x3]\nadd x2,x0,x3",
             "40","200ull",1,True),
            ("read_pair","str x19,[sp,#8]\nldp x3,x4,[sp]\nsub x2,x4,x3",
             "36","44ull",1,False)]:
        entries,code = export(name,program.replace("add x2,x0,x1",ops))
        execute(entries,code,link,expected=expected,saves=saves,read_indexed=tag)
    for name,ops,valid in [
            ("two_parts","str w0,[sp,#8]\nstr w1,[sp,#12]",True),
            ("one_part","str w0,[sp,#8]",False),
            ("one_arm","cbz x1,1f\nstr x1,[sp,#8]\n1:",False),
            ("both_arms","cbz x1,1f\nstr x1,[sp,#8]\nb 2f\n1: str x0,[sp,#8]\n2:",True),
            ("loop_only","cbz x1,2f\n1: str x1,[sp,#8]\nsub x1,x1,#1\ncbnz x1,1b\n2:",False)]:
        export(name,program.replace("add x2,x0,x1",ops+"\nldr x2,[sp,#8]"),
               None if valid else "unmodeled_exception_cleanup")
    for name,load in [
            ("undefined_pair","ldp x2,x3,[sp]"),
            ("outside_read","ldr x2,[sp,#16]"),
            ("overlap_link","ldur x2,[sp,#1]"),
            ("replace_token","ldr x0,[sp]"),
            ("replace_frame","ldr x29,[sp]"),
            ("unknown_read","ldr x2,[sp,x1]"),
            ("heap_read","ldr x2,[x0]")]:
        export(name,program.replace("add x2,x0,x1",load),"unmodeled_exception_cleanup")
    read = program.replace("add x2,x0,x1","ldr x2,[sp,#8]")
    export("before_call",read.replace("bl worker","str x1,[sp,#8]\nbl worker")
           .replace("4,4,16,0","8,4,20,0"))
    export("released_frame",read.replace("str x30,[sp,#-16]!",
           "sub sp,sp,#16\nstr x1,[sp,#8]\nadd sp,sp,#16\nstr x30,[sp,#-16]!")
           .replace("4,4,16,0","16,4,28,0"),"unmodeled_exception_cleanup",16)
    # Releasing a frame through a register must expire the slot even if
    # a later allocation gives it exactly the same address.
    for name,release,valid in [("retain","mov sp,x8",True),
                               ("reallocate","add sp,x8,#16",False)]:
        body = "sub sp,sp,#16\nmov x8,sp\nstr x1,[sp,#8]\n"+release+"\nmov sp,x8\nstr x30,[sp]"
        export("register_"+name,read.replace("str x30,[sp,#-16]!",body)
               .replace("4,4,16,0","24,4,36,0"),None if valid else "unmodeled_exception_cleanup",24)
    export("late_store",read.replace("bl worker","bl worker\nstr x1,[sp,#8]\nbl worker")
           .replace("4,4,16,0","4,12,24,0"),"unmodeled_exception_cleanup")
    # Different landing prefixes must receive their own runtime address.
    # The common store and resume instruction have one physical owner.
    def overlap(operations,second):
        return shared.replace("4,4,8,20,0",f"8,4,4,20,0,8,4,{second},0").replace(
            "add x2,x0,x1\nstr x2,[sp,#8]\nbl _Unwind_Resume",operations)
    joined_index = ("add x2,x0,x1\nmov x3,#8\nb 1f\nadd x2,x0,#8\nmov x3,#8\n"
                    "1: str x2,[sp,x3]\nbl _Unwind_Resume")
    entries,code = export("shared_index",overlap(joined_index,32))
    execute(entries,code,"48",second=32,indexed=True)
    export("shared_index_conflict",overlap(joined_index.replace("mov x3,#8","mov x3,#0",1),32),
           "unmodeled_exception_cleanup")
    common = "1: str x2,[sp,#8]\nbl _Unwind_Resume"
    for name,operations,second,link,count in [
            ("prefixes","add x2,x0,x1\nb 1f\nadd x2,x0,#8\n"+common,28,40,10),
            ("row_back","add x2,x0,x1\n"+common+"\n.cfi_offset 30,-16\nadd x2,x0,#8\nb 1b",32,32,10),
            ("backward","add x2,x0,x1\n"+common+"\nadd x2,x0,#8\nb 1b",32,32,10),
            ("suffix","nop\nadd x2,x0,x1\n"+common,24,36,9)]:
        entries,code = export(name,overlap(operations,second))
        assert entries[0]["cleanup_calls"]==2 and entries[0]["instructions"]==count,entries
        assert code.count("s.enter_cleanup(")==code.count("s.prepare_resume(")==1,code
        assert code.count("s.store_")==2,code
        assert "goto " not in code,code
        assert ("landing ==" in code) == (name!="suffix"),code
        expected = "(mode==5 ? 101ull : 104ull)" if name=="suffix" else "(mode==5 ? 109ull : 104ull)"
        execute(entries,code,str(link),expected=expected,second=second)
    for name,other in [("undefined_prefix","nop"), ("clobber_prefix","str x0,[sp]")]:
        export(name,overlap("add x2,x0,x1\nb 1f\n"+other+"\n"+common,28),
               "unmodeled_exception_cleanup")
    for case, branch, link in [
            ("join","cbz x1,1f\nadd x2,x0,x1\nb 2f\n1: add x2,x0,#8\n2:", "40"),
            ("compare","cmp x1,#0\nb.eq 1f\nadd x2,x0,x1\nb 2f\n1: add x2,x0,#8\n2:", "44"),
            ("sparse","b 3f\n.inst 0xffffffff\n3: cbz x1,1f\nadd x2,x0,x1\n"
                      "b 2f\n1: add x2,x0,#8\n2:", "48"),
            ("exits","tbz x1,#0,1f\nadd x2,x0,x1\nstr x2,[sp,#8]\nbl _Unwind_Resume\n"
                     "1: add x2,x0,#8", "(mode==5 ? 44 : 32)")]:
        entries,code = export(case,program.replace("add x2,x0,x1",branch))
        assert "if (" in code, code
        if case == "sparse":
            assert entries[0]["instructions"] == 11
        else:
            assert "goto " not in code, code
        execute(entries,code,link)
    # Both zero-trip and nonempty loops execute under the same phase-two
    # contract. Verify the physical link after the loop, not the layout ID.
    for name, operations, link, result, loops in [
            ("pre", "mov x2,x0\nmov x3,x1\n1: cbz x3,2f\nadd x2,x2,#1\n"
                    "sub x3,x3,#1\nb 1b\n2:", "48",104,1),
            ("post", "mov x2,x0\nmov x3,x1\ncbz x3,2f\n1: add x2,x2,#1\n"
                     "subs x3,x3,#1\nb.ne 1b\n2:", "48",104,1),
            ("nested", "mov x2,x0\nmov x3,x1\n1: cbz x3,3f\nmov x4,#2\n"
                       "2: add x2,x2,#1\nsub x4,x4,#1\ncbnz x4,2b\n"
                       "sub x3,x3,#1\nb 1b\n3:", "60",107,2)]:
        entries,code = export(name,program.replace("add x2,x0,x1",operations))
        assert code.count("while (") == loops and "goto " not in code, code
        execute(entries,code,link,expected=f"(mode==5 ? 101ull : {result}ull)")
    for name, old, new in [
            ("sink", "add x2,x0,x1", "cbz x1,1f\n2: b 2b\n1: add x2,x0,x1"),
            ("closed", "add x2,x0,x1", "cbz x1,1f\n2: nop\nb 2b\n1: add x2,x0,x1"),
            ("lost_save", "add x2,x0,x1", "1: cbz x1,2f\nstr x0,[sp]\nb 1b\n2: add x2,x0,x1"),
            ("zero_trip", "add x2,x0,x1", "1: cbz x1,2f\nadd x2,x0,x1\nb 1b\n2: nop"),
            ("partial", "add x2,x0,x1", "cbz x1,1f\nadd x2,x0,x1\n1: nop"),
            ("late", "add x2,x0,x1", "cbz x1,1f\nb 2f\n1: add x2,x0,x1\n2: nop"),
            ("flags", "add x2,x0,x1", "b.eq 1f\nnop\n1: add x2,x0,x1"),
            ("flags_join", "add x2,x0,x1", "cbz x0,1f\ncmp x1,#0\n1: b.eq 2f\nnop\n2: add x2,x0,x1"),
            ("condition", "add x2,x0,x1", "cbz x9,1f\nnop\n1: add x2,x0,x1"),
            ("return", "add x2,x0,x1", "cbz x1,1f\nret\n1: add x2,x0,x1"),
            ("mixed", "add x2,x0,x1", "cbz x1,1f\nbl worker\n1: add x2,x0,x1"),
            ("one_slot", "add x2,x0,x1", "cbz x1,1f\nstr x0,[sp]\n1: add x2,x0,x1"),
            ("overwrite", "str x2,[sp,#8]", "str w2,[sp,#4]"),
            ("escape", "str x2,[sp,#8]", "str x2,[sp,#16]"),
            ("payload", "add x2,x0,x1", "add x0,x0,x1"),
            ("undefined", "add x2,x0,x1", "add x2,x0,x7"),
            ("branch", "add x2,x0,x1", "b .Lcleanup"),
            ("volatile", "str x2,[sp,#8]", "str x2,[x0]"),
            ("wrong_runtime", "_Unwind_Resume", "different_function"),
            ("wrong_frame", "bl _Unwind_Resume", ".cfi_def_cfa_offset 32\nbl _Unwind_Resume")]:
        export(name,program.replace(old,new),"unmodeled_exception_cleanup")
    print("Cleanup execution:",prefix,f"{outcomes} host outcomes, {refusals} refusals")


def exception_sites(big):
    prefix = "cleanup-be" if big else "cleanup-le"
    program = """.text
.global _start
.type _start,%function
_start:
.cfi_startproc
.cfi_personality 0x1b,__gxx_personality_v0
.cfi_lsda 0x1b,.Ltable
str x30,[sp,#-16]!
bl helper
ldr x30,[sp],#16
ret
.Lcleanup:
ldr x30,[sp],#16
ret
.cfi_endproc
.size _start,.-_start
.type helper,%function
helper:
add x0,x0,#7
ret
.size helper,.-helper
.type __gxx_personality_v0,%function
__gxx_personality_v0:
ret
.size __gxx_personality_v0,.-__gxx_personality_v0
.section .gcc_except_table,"a",%progbits
.Ltable:
.byte 255,255,1
"""
    invalid = "unverified_exception_table"
    cleanup = "unmodeled_exception_cleanup"
    unverified = "unverified_unwind_frame"
    cases = [
        ("protected", [4,4,16,0], None),
        ("inside", [0,8,16,0], None),
        ("load", [4,4,16,0], cleanup),
        ("frame_missing", [4,4,16,0], unverified),
        ("frame_slot", [4,4,16,0], unverified),
        ("frame_base", [4,4,16,0], unverified),
        ("frame_depth", [4,4,16,0], unverified),
        ("frame_late", [4,4,16,0], unverified),
        ("frame_signed", [4,4,16,0], unverified),
        ("frame_restore", [4,4,16,0], cleanup),
        ("frame_pair", [4,4,16,0], cleanup),
        ("frame_swap", [4,4,16,0], unverified),
        ("frame_join", [16,4,28,0], cleanup),
        ("frame_revoke", [16,4,28,0], unverified),
        ("floating", [4,4,16,0], cleanup),
        ("branch_load", [4,4,16,0], cleanup),
        ("forward", [4,4,16,0], None),
        ("forward_load", [4,4,16,0], cleanup),
        ("cycle", [4,4,16,0], None),
        ("cycle_load", [4,4,16,0], cleanup),
        ("boundary", [0,4,16,0,4,4,0,0,8,4,16,0], None),
        ("gap", [0,4,16,0,8,4,16,0], "uncovered_exception_call"),
        ("truncated", [4,4,16], invalid),
        ("overlap", [0,8,0,0,4,4,16,0], invalid),
        ("overflow", [255]*9+[2,4,16,0], invalid),
        ("misaligned", [4,4,17,0], invalid),
        ("outside", [4,4,24,0], invalid),
        ("action", [4,4,16,1], invalid),
        ("unknown", [4,4,0,0], invalid),
        ("variant_personality", [4,4,16,0], invalid),
        ("variant_alias", [4,4,16,0], invalid),
        ("tail", [4,4,16,0], None),
    ]
    for name, data, reason in cases:
        path = prefix+"-"+name
        source = program + ".byte " + ",".join(map(str,[len(data),*data])) + "\n"
        if name == "unknown":
            source = source.replace("__gxx_personality_v0", "other_personality")
        elif name == "variant_personality":
            source = source.replace(".type __gxx_personality_v0,%function",
                                    ".type __gxx_personality_v0,%function\n.variant_pcs __gxx_personality_v0")
        elif name == "variant_alias":
            source = source.replace("__gxx_personality_v0:\n", "__gxx_personality_v0:\n"
                                    ".type alias,%function\n.variant_pcs alias\nalias:\n")
        if name == "tail":
            source = source.replace("str x30,[sp,#-16]!\nbl helper", "nop\nb helper")
        if name.startswith("frame_"):
            source = source.replace("add x0,x0,#7", "ldr x0,[x0]")
        if reason in (cleanup, unverified):
            rules = ".cfi_def_cfa_offset 16\n.cfi_offset 30,-16\n"
            if name == "frame_slot":
                rules = rules.replace("-16", "-8")
            elif name == "frame_base":
                rules += ".cfi_def_cfa_register 29\n"
            elif name == "frame_depth":
                rules = rules.replace("offset 16", "offset 32")
            elif name == "frame_signed":
                rules += ".cfi_escape 0x2d\n"
            elif name == "frame_restore":
                rules += ".cfi_remember_state\n.cfi_restore 30\n.cfi_restore_state\n"
            elif name in ("frame_join", "frame_revoke"):
                # Normal return always reloads the first copy. Only the
                # second copy is named by the unwind rule at the join.
                alternate = "str w0,[sp,#8]" if name == "frame_revoke" else "nop"
                source = source.replace("bl helper",
                    "str x30,[sp,#8]\ncbz x1,1f\n"+alternate+"\n1: bl helper")
                rules = rules.replace("-16", "-8")
            elif name in ("frame_pair", "frame_swap"):
                source = source.replace("str x30,[sp,#-16]!", "stp x29,x30,[sp,#-16]!")
                source = source.replace("ldr x30,[sp],#16", "ldp x29,x30,[sp],#16")
                if name == "frame_pair":
                    rules = rules.replace("30,-16", "29,-16\n.cfi_offset 30,-8")
                else:
                    rules += ".cfi_offset 29,-8\n"
            if name == "frame_late":
                source = source.replace("bl helper\n", "bl helper\n"+rules)
            elif name != "frame_missing":
                source = source.replace("bl helper", rules+"bl helper")
        extra = name.startswith(("forward", "cycle"))
        if extra:
            # A finite return is reachable from either member. A single
            # potential fault in the second member must invalidate both.
            leaf = "ldr x0,[x0]" if name.endswith("_load") else "sub x0,x0,#1"
            last = "b helper" if name.startswith("cycle") else "ret"
            source = source.replace("add x0,x0,#7\nret\n.size helper,.-helper",
                "cbz x0,1f\nb second\n1: ret\n.size helper,.-helper\n"
                ".type second,%function\nsecond:\n"+leaf+"\n"+last+"\n.size second,.-second")
        elif name in ("load", "floating", "branch_load"):
            body = {"load": "ldr x0,[x0]", "floating": "fadd d0,d0,d1",
                    "branch_load": "cbz x1,1f\nldr x0,[x0]\n1: nop"}
            source = source.replace("add x0,x0,#7", body[name])
        (cli.root/"cleanup.S").write_text(source)
        cli.call("ccache","aarch64-linux-gnu-gcc","-mbig-endian" if big else "-mlittle-endian",
                 "-c","cleanup.S","-o","cleanup.o")
        cli.call("aarch64-linux-gnu-ld","-EB" if big else "-EL","--eh-frame-hdr",
                 "-o",path,"cleanup.o")
        rows = cli.export(path,path+"-out",3 if reason else 0)
        root = next(row for row in rows if row["symbol"] == "_start")
        assert len(rows) == 3 + extra and root.get("refused") == reason, (name, rows)
        if reason:
            call_offset = 16 if name in ("frame_join", "frame_revoke") else 4
            assert root["byte_offset"] == call_offset and "source" not in root, root
        for row in rows:
            if row is root:
                continue
            if name.startswith("variant_") and row["symbol"] == "__gxx_personality_v0":
                assert row["refused"] == "unsupported_variant_pcs", rows
            else:
                assert "source" in row, rows
    print("Exception sites:", prefix, len(cases))


def frame_ranges(big):
    order = ">" if big else "<"
    name = "frame-be" if big else "frame-le"
    program = """.text
.global _start
.type _start,%function
_start:
.cfi_startproc
str x30,[sp,#-16]!
bl helper
ldr x30,[sp],#16
ret
.cfi_endproc
.size _start,.-_start
.balign 64
.type helper,%function
helper:
.cfi_startproc
add x0,x0,#7
ret
.cfi_endproc
.size helper,.-helper
"""
    def link_variants(prefix, option):
        for variant in ("full","zero","stripped"):
            path = prefix+"-"+variant
            source = program.replace(".size helper,.-helper",".size helper,0") if variant=="zero" else program
            (cli.root/"unwind.S").write_text(source)
            cli.call("ccache","aarch64-linux-gnu-gcc","-mbig-endian" if big else "-mlittle-endian",
                     "-c","unwind.S","-o","unwind.o")
            cli.call("aarch64-linux-gnu-ld","-EB" if big else "-EL",option,
                     *(["-s"] if variant=="stripped" else []),"-o",path,"unwind.o")
            rows = cli.export(path,path+"-out")
            assert [row["size"] for row in rows]==[16,8], rows
            sources = [(cli.root/(path+"-out")/row["source"]).read_bytes() for row in rows]
            if variant=="full":
                expected = sources
                full = (cli.root/path).read_bytes()
            else:
                assert sources==expected
                assert rows[1]["evidence"]=="frame_range"
                assert rows[1]["symbol"]==("helper" if variant=="zero" else "")
        return full, expected, (cli.root/path).read_bytes()

    _, _, raw = link_variants(name+"-plain","--no-eh-frame-hdr")

    def get(fmt, pos):
        return struct.unpack_from(order+fmt,raw,pos)[0]

    sh = get("Q",40)
    strings = get("Q",sh+64*get("H",62)+24)
    section = next(i for i in range(sh,sh+64*get("H",60),64)
                   if raw.startswith(b".eh_frame\0",strings+get("I",i)))
    start = get("Q",section+24)
    size = get("Q",section+32)
    first = start+4+get("I",start)
    last = first+4+get("I",first)
    assert last+4+get("I",last)<=start+size
    for tag,fmt,pos,value in (("flags","Q",section+8,3),
                              ("short","Q",section+32,last-start+8),
                              ("broken","I",last+4,1),("early-end","I",last,0)):
        image = bytearray(raw)
        struct.pack_into(order+fmt,image,pos,value)
        (cli.root/name).write_bytes(image)
        assert not cli.export(name,name+"-plain-"+tag,3)
    # A clean terminator keeps the preceding frame, but cannot supply
    # the callee that was removed from the stream.
    image = bytearray(raw)
    image[last:start+size] = bytes(start+size-last)
    (cli.root/name).write_bytes(image)
    rows = cli.export(name,name+"-plain-terminator",3)
    assert len(rows)==1 and rows[0]["refused"]=="unresolved_call_target",rows
    for tag,image in (("no-metadata",without_sections(raw,order)),("unnamed",bytearray(raw))):
        if tag=="unnamed":
            struct.pack_into(order+"I",image,section,0)
        (cli.root/name).write_bytes(image)
        rows = cli.export(name,name+"-"+tag)
        assert [(r["size"],r["evidence"]) for r in rows]==[(16,"entry"),(8,"direct_call")],rows

    full, expected, indexed = link_variants(name,"--eh-frame-hdr")
    raw = without_sections(indexed,order)
    (cli.root/name).write_bytes(raw)
    rows = cli.export(name,name+"-out")
    assert [row["size"] for row in rows]==[16,8]
    assert all(row["evidence"]=="frame_range" for row in rows)
    assert [(cli.root/(name+"-out")/row["source"]).read_bytes() for row in rows]==expected

    ph = get("Q",32)
    header = next(i for i in range(ph,ph+56*get("H",56),56) if get("I",i)==0x6474e550)
    table = get("Q",header+8)
    sh = struct.unpack_from(order+"Q",indexed,40)[0]
    count = struct.unpack_from(order+"H",indexed,60)[0]
    frame_start = table+4+get("i",table+4)
    section = next(i for i in range(sh,sh+64*count,64)
                   if struct.unpack_from(order+"Q",indexed,i+24)[0]==frame_start)
    image = bytearray(indexed)
    struct.pack_into(order+"Q",image,section+32,table+get("i",table+24)-frame_start)
    (cli.root/name).write_bytes(image)
    assert not cli.export(name,name+"-index-outside-section",3)
    image = bytearray(indexed)
    struct.pack_into(order+"I",image,table+8,0xffffffff)
    (cli.root/name).write_bytes(image)
    assert not cli.export(name,name+"-invalid-index",3)
    frame = table+get("i",table+16)
    # A bogus pointer to a record interior, a mismatched table key or
    # malformed CIE must not contribute even a partial index.
    for tag,pos,value in (("count",table+8,0xffffffff),("pointer",table+16,get("I",table+16)+4),
                          ("start",table+20,get("I",table+20)+4),("link",frame+4,0xfffffffc),
                          ("length",frame,0xfffffffc)):
        image = bytearray(raw)
        struct.pack_into(order+"I",image,pos,value)
        (cli.root/name).write_bytes(image)
        assert not cli.export(name,name+"-"+tag,3)
    # The final entry must not identify the table or CIE as code even
    # when both share the same executable PT_LOAD as the actual functions.
    for tag,target in (("header-alias",table),("cie-alias",table+4+get("i",table+4))):
        image = bytearray(raw)
        second = table+get("i",table+24)
        struct.pack_into(order+"i",image,table+20,target-table)
        struct.pack_into(order+"i",image,second+8,target-(second+8))
        (cli.root/name).write_bytes(image)
        rows = cli.export(name,name+"-"+tag,3)
        assert len(rows)==1 and rows[0]["refused"]=="unresolved_call_target",rows
    image = bytearray(full)
    struct.pack_into(order+"I",image,frame+12,12)
    (cli.root/name).write_bytes(image)
    rows = cli.export(name,name+"-conflict",3)
    assert rows[0]["refused"]=="function_range" and "source" in rows[1], rows
    struct.pack_into(order+"I",image,table+8,0xffffffff)
    (cli.root/name).write_bytes(image)
    rows = cli.export(name,name+"-fallback")
    assert [row["size"] for row in rows]==[16,8]
    print("Frame range differential:",name,"indexed and unindexed, symbols, zero size, stripped, sectionless, conflicts")


def dynamic_symbols():
    functions = [cli.function("export_" + str(i), f"add x0,x0,#{i}\nret")
                 for i in range(35)]
    cli.assemble("exports", "".join(functions) + ".data\n.quad external_data\n")
    for style in ("sysv", "gnu", "both"):
        cli.call("aarch64-linux-gnu-ld", "-shared", "--hash-style=" + style,
                 "exports.o", "-o", style)
        stripped = without_sections((cli.root / style).read_bytes(), "<")
        (cli.root / (style + "-bare")).write_bytes(stripped)

        def sources(name):
            rows = cli.export(name, name + "-out")
            assert len(rows) == len(functions), rows
            return {(r["symbol"], r["va"]):
                    (cli.root / (name + "-out") / r["source"]).read_bytes() for r in rows}
        assert sources(style) == sources(style + "-bare")

    def read(at, fmt="Q"):
        return struct.unpack_from("<" + fmt, stripped, at)[0]
    headers = range(read(32), read(32) + 56 * read(56, "H"), 56)
    dynamic = next(p for p in headers if read(p, "I") == 2)
    start = read(dynamic + 8)
    tags = {read(p): p for p in range(start, start + read(dynamic + 32), 16)}
    def offset(tag):
        va = read(tags[tag] + 8)
        base = next(p for p in headers if read(p, "I") == 1 and
                    0 <= va - read(p + 16) < read(p + 32))
        return read(base + 8) + va - read(base + 16)
    gnu = offset(0x6ffffef5)
    buckets = gnu + 16 + read(gnu + 8, "I") * 8
    chains = buckets + read(gnu, "I") * 4
    first = read(gnu + 4, "I")
    last = chains + 4 * (read(offset(4) + 4, "I") - first - 1)
    assert read(last, "I") & 1
    bad = [
        (last, "I", read(last, "I") & ~1, "gnu_hash_chain"),
        (tags[11]+8, "Q", 8, "dynamic_symbol_table"),
        (tags[6]+8, "Q", read(tags[5]+8), "dynamic_symbol_overlap"),
        (offset(4)+4, "I", 0xffffffff, "sysv_hash_header"),
        (offset(4)+8, "I", 0xffffffff, "sysv_hash_index"),
        (gnu+8, "I", 3, "gnu_hash_header"),
        (buckets, "I", 0xffffffff, "gnu_hash_bucket"),
        (offset(5), "B", 1, "symbol_strings"),
        (offset(6)+24*read(gnu+4,"I"), "I", 0xffffffff, "symbol_name"),
    ]
    for pos, fmt, value, error in bad:
        changed = bytearray(stripped)
        struct.pack_into("<" + fmt, changed, pos, value)
        (cli.root / "invalid-bare").write_bytes(changed)
        result = json.loads(cli.call(cli.cli, "i", "--json", "invalid-bare", code=1))
        assert result["error"] == error, (error, result)
    # Missing section headers must not weaken loader or code range checks.
    for label, at, fmt, value in (
            ("unknown_stream", tags[7], "Q", 17),
            ("outside_symbols", offset(7) + 12, "I", 0xffffffff),
            ("executable_write", offset(7), "Q", read(offset(6) + 24 * first + 8))):
        changed = bytearray(stripped)
        struct.pack_into("<" + fmt, changed, at, value)
        (cli.root / label).write_bytes(changed)
        rows = cli.export(label, label + "-out", 3)
        assert len(rows) == len(functions) and all(
            row.get("refused") == "dynamic_binding_unverified" for row in rows), rows
    print("Sectionless: 35 functions x 3 hash layouts,", len(bad), "metadata errors, 3 unsafe images")


def packed_images(big):
    # The local linker packs 130 consecutive pointers and one sparse pointer.
    # An external data symbol keeps a separate ordinary RELA record alive.
    name = "packed-be" if big else "packed-le"
    order = ">" if big else "<"
    program = cli.function("identity", "add x0,x0,#7\nret") + """
.data
.balign 8
.rept 130
.quad .text
.endr
.space 1024
.quad .text
.quad external_data
"""
    (cli.root / (name + ".S")).write_text(program, encoding="ascii")
    cli.call("ccache", "aarch64-linux-gnu-gcc", "-mbig-endian" if big else "-mlittle-endian",
             "-c", name + ".S", "-o", name + ".o")
    def link(out, mode):
        cli.call("aarch64-linux-gnu-ld", "-EB" if big else "-EL", "-shared", "-z",
                 mode, name + ".o", "-o", out)
        rows = cli.export(out, out + "-out")
        assert len(rows) == 1 and rows[0]["symbol"] == "identity", rows
        return (cli.root / (out + "-out") / rows[0]["source"]).read_bytes()

    packed = link(name, "pack-relative-relocs")
    assert packed == link(name + "-plain", "nopack-relative-relocs")
    raw = (cli.root / name).read_bytes()
    bare = name + "-bare"
    (cli.root / bare).write_bytes(without_sections(raw, order))
    rows = cli.export(bare, bare + "-out")
    assert len(rows) == 1 and (cli.root / (bare + "-out") / rows[0]["source"]).read_bytes() == packed
    def read(at, fmt="Q"):
        return struct.unpack_from(order + fmt, raw, at)[0]
    headers = range(read(32), read(32) + 56 * read(56, "H"), 56)
    dynamic = next(p for p in headers if read(p, "I") == 2)
    start = read(dynamic + 8)
    tags = {read(p): p for p in range(start, start + read(dynamic + 32), 16)}
    def offset(tag):
        va = read(tags[tag] + 8)
        base = next(p for p in headers if read(p, "I") == 1 and
                    0 <= va - read(p + 16) < read(p + 32))
        return read(base + 8) + va - read(base + 16)
    table = offset(36)
    first = read(table)
    assert read(tags[35] + 8) == 40 and read(table + 8) == 2**64 - 1
    assert read(offset(7)) == first + 2072
    # Empty bitmap still advances 63 slots. The next high bit selects slot 126.
    padded = bytearray(raw)
    struct.pack_into(order + "QQ", padded, table + 8, 1, 1 + (1 << 63))
    path = name + "-empty"
    (cli.root / path).write_bytes(padded)
    rows = cli.export(path, path + "-out")
    assert (cli.root / (path + "-out") / rows[0]["source"]).read_bytes() == packed
    cases = [
        ("bitmap_first", table, 3), ("duplicate", table + 8, first),
        ("partial_overlap", table + 8, first + 6),
        ("backward", table + 32, first + 8),
        ("overflow", table, 2**64 - 2),
        ("dynamic", table, read(dynamic + 16)),
        ("bad_size", tags[35] + 8, 32), ("bad_stride", tags[37] + 8, 16),
        ("missing", tags[37], 24), ("wrong_table", tags[36] + 8, read(tags[36] + 8) + 8),
        ("rela_conflict", table + 32, first + 2072),
        ("rela_partial", table + 32, first + 2066),
        ("bitmap_conflict", offset(7), first + 63 * 8),
        ("past_end", table + 32, first + 2080),
        ("bitmap_overrun", table + 24, first + 2064),
        ("empty_advance", table + 32, first + 1400),
    ]
    for label, at, value in cases:
        changed = bytearray(padded if label == "empty_advance" else raw)
        if label == "bitmap_overrun":
            struct.pack_into(order + "Q", changed, table + 32, 1 + (1 << 63))
        struct.pack_into(order + "Q", changed, at, value)
        path = name + "-" + label
        (cli.root / path).write_bytes(changed)
        rows = cli.export(path, path + "-out", 3)
        assert len(rows) == 1 and rows[0].get("refused") == "dynamic_binding_unverified", rows
        if label in ("bitmap_conflict", "bitmap_overrun", "dynamic", "bad_stride"):
            (cli.root / (path + "-bare")).write_bytes(without_sections(changed, order))
            assert cli.export(path + "-bare", path + "-bare-out", 3) == rows
    print(name, "RELR vs RELA, 131 relative pointers and", len(cases), "refusal paths")


def dynamic_images(register_call=False):
    # The guest reports its runtime anchor separately from the computed PCs.
    program = """.text
.global _start
_start:
    bl outer
    adr x3,outer
    sub sp,sp,#32
    stp x0,x1,[sp]
    stp x2,x3,[sp,#16]
    mov x0,#1
    mov x1,sp
    mov x2,#32
    mov x8,#64
    svc #0
    mov x0,#0
    mov x8,#93
    svc #0
.global outer
.protected outer
.type outer,%function
outer:
    str x30,[sp,#-16]!
    adr x0,inner
    adrp x1,inner
    bl inner
    ldr x30,[sp],#16
    ret
.size outer,.-outer
.type inner,%function
inner:
    mov x2,x30
    ret
.size inner,.-inner
.data
.balign 8
.quad inner
"""
    if register_call:
        program = program.replace("bl inner", "adr x9,1f\n    br x9\n    .quad 0xffffffffffffffff\n1:  adr x0,inner\n    blr x0")
    cli.assemble("rebased",program)
    cli.call("aarch64-linux-gnu-ld","-pie","--no-dynamic-linker","--no-relax","rebased.o","-o","pie")
    cli.call("aarch64-linux-gnu-ld","-shared","--no-relax","rebased.o","-o","shared")
    for name in ("pie","shared"):
        rows=cli.export(name,name+"-out")
        assert [r["symbol"] for r in rows]==["outer","inner"],rows
        source="\n".join((cli.root/(name+"-out")/r["source"]).read_text() for r in rows)
        assert "s.function_address(0)" in source and "function_1(s);" in source,source
        if name=="pie":
            recovered=source
            outer,inner=[r["va"] for r in rows]
    # Select the guest's returning outer function as discovery root.
    # Keep the original guest harness for the execution oracle.
    cli.call("aarch64-linux-gnu-ld","-pie","--no-dynamic-linker","--no-relax",
             "-e","outer","-s","rebased.o","-o","pie-entry")
    rows = cli.export("pie-entry","pie-entry-out")
    assert [(r["va"],r["evidence"]) for r in rows]==[(outer,"entry"),(inner,"register_call" if register_call else "direct_call")]
    discovered = "\n".join((cli.root/"pie-entry-out"/r["source"]).read_text() for r in rows)
    assert discovered == recovered
    recovered = discovered
    host="""#include <cstdlib>
#include <cstdio>
using u64=unsigned long long;
struct RegisterState {
  u64 x0=0,x1=0,x2=0,x9=0,x30=42,sp=16,slot=0,anchor=0;
  u64 function_address(unsigned id) const {if(id)std::abort();return anchor;}
  template<unsigned bits> void store_le(u64 a,u64 v,bool stack,bool tag){
    if(bits!=64 || a || !stack || !tag) std::abort();
    slot=v;
  }
  template<unsigned bits> u64 load_le(u64 a,bool stack,bool tag){
    if(bits!=64 || a || !stack || !tag) std::abort();
    return slot;
  }
};
"""+recovered+"""
int main(int argc,char** argv){
  RegisterState s;
  s.anchor=std::strtoull(argv[1],nullptr,10);
  function_0(s);
  if(s.sp!=16 || s.x30!=42)return 1;
  u64 data[]={s.x0,s.x1,s.x2,s.anchor};
  return std::fwrite(data,8,4,stdout)!=4;
}
"""
    (cli.root/"pie.cc").write_text(host)
    cli.call("ccache",sys.argv[2],"-std=c++20","-O2","-c","pie.cc","-o","pie-host.o")
    cli.call(sys.argv[2],"pie-host.o","-o","pie-host")
    expected=subprocess.check_output(["qemu-aarch64","pie"],cwd=cli.root)
    anchor=struct.unpack("<4Q",expected)[3]
    for base in (anchor,outer+0x200000,outer+0x180000000):
        result=subprocess.check_output([cli.root/"pie-host",str(base)],cwd=cli.root)
        if base==anchor:
            assert result==expected,(result,expected)
        address=base+inner-outer
        assert struct.unpack("<4Q",result)==(address,address&~4095,base+(36 if register_call else 16),base)

    # Preserve section metadata while corrupting only the loader's view.
    raw=(cli.root/"pie").read_bytes()
    def read(at):
        return struct.unpack_from("<Q",raw,at)[0]
    ph=read(32)
    headers=range(ph,ph+56*struct.unpack_from("<H",raw,56)[0],56)
    dynamic=next(p for p in headers if read(p)&0xffffffff==2)
    start=read(dynamic+8)
    tags={}
    for p in range(start,start+read(dynamic+32),16):
        if not read(p):
            break
        tags[read(p)]=p
    table=read(tags[7]+8)
    load=next(p for p in headers if read(p)&0xffffffff==1 and
              read(p+16)<=table<read(p+16)+read(p+32))
    reloc=read(load+8)+table-read(load+16)
    for name,at,value in (("bad_dynamic",dynamic+16,read(dynamic+16)+16),
                          ("dynamic_write",reloc,read(dynamic+16)),
                          ("bad_table",tags[7]+8,table+8),
                          ("bad_entry",tags[9]+8,16),
                          ("text_tag",tags[7],22),
                          ("text_write",reloc,outer),
                          ("unknown_write",reloc+8,0xdead)):
        changed=bytearray(raw)
        struct.pack_into("<Q",changed,at,value)
        (cli.root/name).write_bytes(changed)
        refused=cli.export(name,name+"-out",3)
        assert len(refused)==2 and all(r.get("refused") in
            ("dynamic_binding_unverified","unresolved_relocation") for r in refused),refused

    # Leave the target default-visible even though the link resolved a local BL.
    public=program.replace(".type inner", ".global inner\n.type inner")
    cli.assemble("public",public)
    cli.call("aarch64-linux-gnu-ld","-shared","-Bsymbolic","public.o","-o","public")
    results=cli.export("public","public-out",3)
    assert results[0]["refused"]=="preemptible_call_target" and "source" in results[1],results
    # A PLT entry has no direct function proof. Its relocation is confined to
    # writable data and must not poison the unrelated caller or leaf.
    mixed=program+cli.function("importer","str x30,[sp,#-16]!\nbl imported\nldr x30,[sp],#16\nret")
    cli.assemble("mixed",mixed)
    cli.call("aarch64-linux-gnu-ld","-shared","mixed.o","-o","mixed")
    entries={r["symbol"]:r for r in cli.export("mixed","mixed-out",3)}
    assert "source" in entries["outer"] and "source" in entries["inner"],entries
    assert entries["importer"]["refused"]=="unresolved_call_target",entries
    print("BLR" if register_call else "BL", "dynamic images: PIE guest, 3 runtime anchors, DSO, isolated PLT and 8 refusal paths")


def relocation_boundaries():
    def caller(name, site):
        return cli.function(name, "str x30,[sp,#-16]!\n"+site+"\nldr x30,[sp],#16\nret")

    fix = ".reloc .,R_AARCH64_CALL26,local_target\n"
    program = (caller("weak_case","bl weak_target") +
               caller("global_case","bl global_target") +
               caller("missing_case","bl absent") +
               caller("duplicate_case",fix+fix+".inst 0x94000000") +
               caller("wrong_opcode",fix+"nop") +
               caller("interior_case","bl local_target+4") +
               caller("partial_case",fix+".reloc .+2,R_AARCH64_ABS16,local_target\n.inst 0x94000000") +
               caller("two_calls","bl local_target\nbl local_target") +
               caller("placeholder",fix+".inst 0x97ffffff"))
    tails = {
        "wrong_register_jump": (fix.replace("CALL26","JUMP26")+"br x8", "invalid_call_fixup"),
        "wrong_register": (fix+"blr x8", "invalid_call_fixup"),
        "wrong_link": (fix+".inst 0x14000000", "invalid_call_fixup"),
        "wrong_jump": (fix.replace("CALL26","JUMP26")+".inst 0x94000000", "invalid_call_fixup"),
        "dirty_stack": ("sub sp,sp,#16\nb local_target", "unbalanced_stack"),
        "dirty_saved": ("str x19,[sp,#-16]!\nmov x19,x0\nadd sp,sp,#16\nb local_target", "unrestored_register"),
        "dirty_link": ("str x30,[sp,#-16]!\nbl local_target\nadd sp,sp,#16\nb local_target", "unrestored_register"),
        "weak_tail": ("b weak_target", "unresolved_relocation"),
        "missing_tail": ("b absent", "unresolved_relocation"),
    }
    for name,(body,_) in tails.items():
        program += cli.function(name,body)
    program += cli.function("mixed_tail","cbz x0,1f\nb local_target\n1: ret")
    program += """.section .text.other,"ax"
.type local_target,%function
local_target:
    add x0,x0,#1
    ret
.size local_target,.-local_target
"""
    program += cli.function("global_target","ret")
    program += cli.function("weak_target","ret").replace(".global weak_target",".weak weak_target")
    cli.assemble("relocations",program)
    rows = cli.export("relocations.o","relocations-out",3)
    entries = {r["symbol"]:r for r in rows}
    for name in ("weak_case","global_case","missing_case","duplicate_case","partial_case"):
        assert entries[name].get("refused")=="unresolved_relocation", entries[name]
    assert entries["wrong_opcode"].get("refused")=="invalid_call_fixup",entries["wrong_opcode"]
    assert entries["interior_case"].get("refused") in ("unresolved_call_target","unresolved_relocation")
    for name,(_,reason) in tails.items():
        assert entries[name].get("refused")==reason,entries[name]
    mixed = (cli.root/"relocations-out"/entries["mixed_tail"]["source"]).read_text()
    target = entries["local_target"]["id"].replace("function_", "scalar_")
    assert "scalar_projection" not in entries["mixed_tail"]
    assert "s.require_direct_jump(" in mixed and "s.x0 = "+target+"(s.x0);" in mixed, mixed
    for name,count in (("two_calls",2),("placeholder",1)):
        source = (cli.root/"relocations-out"/entries[name]["source"]).read_text()
        assert source.count("s.require_direct_call(")==count
        assert source.count("s.x0 = "+target+"(s.x0);")==count
    print("CALL26 boundaries: immediate and register opcode checks, 2 resolved callers")


def masked_stack(big):
    # Return relative stack addresses so the host and guest need not share
    # a stack. The middle two writes depend on the preceding masked result.
    start = """.text
.global _start
_start:
    bl probe
    sub sp,sp,#32
    stp x0,x1,[sp]
    stp x2,x3,[sp,#16]
    mov x1,sp
    mov x0,#1
    mov x2,#32
    mov x8,#64
    svc #0
    mov x0,#0
    mov x8,#93
    svc #0
"""
    probe = """mov x9,sp
sub x8,sp,#1
and sp,x8,#-16
sub x0,sp,x9
add x8,sp,#7
eor sp,x8,#7
sub x1,sp,x9
add x8,sp,#31
and sp,x8,#-16
sub x2,sp,x9
sub x3,x8,x9
ret"""
    name = "stack-be" if big else "stack-le"
    link(name, start + cli.function("probe", probe), big=big)
    folder = name + "-out"
    [row] = cli.export(name, folder)
    host = """
#include <cstdio>
using u64 = unsigned long long;
struct RegisterState {
    u64 sp=0x1111222233334440ull, x0=0, x1=0, x2=0, x3=0, x8=0, x9=0;
};
"""
    host += (cli.root/folder/row["source"]).read_text()
    host += """
int main() {
    RegisterState s;
    const auto entry = s.sp;
    function_0(s);
    if (s.sp != entry) return 1;
    u64 values[]{s.x0, s.x1, s.x2, s.x3};
    return std::fwrite(values, 8, 4, stdout) != 4;
}
"""
    (cli.root/"masked.cc").write_text(host)
    cli.call("ccache", sys.argv[2], "-std=c++20", "-O2", "-c", "masked.cc", "-o", "masked.o")
    cli.call(sys.argv[2], "masked.o", "-o", "masked-host")
    actual = struct.unpack("<4q", subprocess.check_output([cli.root/"masked-host"], cwd=cli.root))
    assert actual == (-16, -16, 0, 15), actual
    emulator = "qemu-aarch64_be" if big else "qemu-aarch64"
    for cpu in ("cortex-a53", "max"):
        raw = subprocess.check_output([emulator, "-cpu", cpu, name], cwd=cli.root)
        expected = struct.unpack(">4q" if big else "<4q", raw)
        assert expected == actual, (name, cpu, expected, actual)


def frame_aliases():
    # Use a dirty saved register so dropping the stack origin, or silently
    # accepting an overlapping store, changes the observable outcome.
    prefix = "stp x29,x30,[sp,#-32]!\nmov x29,sp\n"
    suffix = "\nldp x29,x30,[sp],#32\nret"
    ok = {
        "aligned_mask": "add x8,x29,#15\nand sp,x8,#-16",
        "negative_mask": "sub x8,x29,#1\nand sp,x8,#-16\nadd sp,sp,#16",
        "xor_low": "add x8,x29,#1\neor sp,x8,#1",
        "flag_address": "adds x8,sp,#16\nstr x0,[x8]",
        "flag_index_alias": "mov w8,#1\nadds x8,sp,w8,uxtb #4\nstr x0,[x8]",
        "flag_restore": "subs x8,sp,#16\nmov sp,x8\nmov sp,x29",
        "register_adjust": "mov x8,#2\nsub sp,x29,w8,uxtb #4\nadd sp,sp,x8,lsl #4",
        "register_zero": "sub sp,x29,xzr\nadd sp,sp,wzr,sxtw",
        "register_alias": "mov x8,#1\nadd x8,sp,w8,uxtw #4\nstr x0,[x8]",
        "register_phi": "mov x8,#2\ncbz x0,1f\nmov x8,#2\n1: sub sp,sp,x8,lsl #4\nmov sp,x29",
        "rebase_join": "mov x8,sp\ncbz x0,1f\nmov x8,x29\n1: sub sp,x8,#16\nadd sp,x8,#0",
        "rebase_after_call": "sub sp,x29,#16\nbl leaf\nmov sp,x29",
        "rebase_after_blr": "sub sp,x29,#16\nadr x8,leaf\nblr x8\nmov sp,x29",
        "new_origin": "sub sp,x29,#32\nmov x9,sp\nadd sp,x9,#32",
        "old_base": "add x8,sp,#16\nst1 {v0.16b},[x8],x1",
        "after_call": "bl leaf\nstr x0,[x29,#16]",
        "signed_index": "add x8,sp,#24\nmov w9,#-8\nstr x1,[x8,w9,sxtw]",
        "copied": "mov x8,x29\nmov x9,x8\nstr x1,[x9,#24]",
    }
    bad = {
        "masked_overlap": "add x8,x29,#7\nand sp,x8,#-16\nmov x9,sp\nstr x0,[x9]",
        "released_save": "add sp,x29,#32\nmov sp,x29",
        "lost_writeback": "add x8,sp,#16\nst1 {v0.16b},[x8],x1\nstr x0,[x8]",
        "overlap": "strb w0,[x29,#7]",
        "partial": "stur w0,[x29,#6]",
        "unknown": "mov x8,sp\nstr x0,[x8,x1]",
        "different": "mov x8,sp\ncbz x0,1f\nadd x8,x8,#16\n1: str x1,[x8]",
        "loop": "add x8,sp,#16\n1: cbz x0,2f\nsub x8,x8,#16\nb 1b\n2: str x1,[x8]",
        "clobbered": "mov x8,sp\nbl leaf\nstr x0,[x8,#16]",
        "narrowed": "mov x8,sp\nmov w8,w8\nstr x0,[x8,#16]",
        "status": "mov x8,sp\nadd x9,sp,#16\nstxr w8,x0,[x9]\nstr x1,[x8,#16]",
        "pair": "mov x8,sp\nldp x7,x8,[sp]\nstr x1,[x8,#16]",
        "rebased": "mov x8,sp\nstr x0,[x8,#16]!\nstur x1,[x8,#-16]",
        "outside": "str x1,[x29,#32]",
        "below": "stur x1,[x29,#-8]",
    }
    rejected = {
        "narrow_stack_value": ("add w8,wsp,#0\nmov sp,x8","unproven_stack_base"),
        "narrow_mask": ("and wsp,w29,#-16","stack_pointer_operand"),
        "unknown_mask": ("and sp,x29,#-32","unproven_stack_mask"),
        "or_misaligned": ("orr sp,x29,#1","unaligned_stack_adjustment"),
        "mask_zero": ("orr sp,xzr,#0xff","unproven_stack_base"),
        "narrow_stack_base": ("mov wsp,w29","stack_pointer_operand"),
        "narrow_stack_index": ("add wsp,wsp,wzr,uxtw","stack_pointer_operand"),
        "narrow_stack_dest": ("add wsp,wsp,#0","stack_pointer_operand"),
        "stale_stack_flags": ("cmp xzr,xzr\nmov x10,#16\nadds x8,sp,#16\nstr x0,[x8]\n"
                              "csel x9,xzr,x10,eq\nsub sp,sp,x9\nmov sp,x29","unproven_stack_index"),
        "unknown_adjust": ("sub sp,sp,x0","unproven_stack_index"),
        "unknown_address": ("add x8,sp,x1\nmov sp,x8","unproven_stack_base"),
        "unknown_pair": ("sub sp,x29,x0","unproven_stack_index"),
        "unaligned_adjust": ("mov w8,#1\nsub sp,sp,w8,uxtb #3","unaligned_stack_adjustment"),
        "above_adjust": ("mov x8,#-3\nsub sp,sp,w8,sxth #4","stack_above_entry"),
        "changed_index": ("mov x8,#0\n1: add x9,sp,x8\nmov sp,x9\nmov x8,#16\ncbnz x0,1b","unproven_stack_base"),
        "missing_origin": ("mov sp,x0","unproven_stack_base"),
        "literal_origin": ("mov x8,#0\nmov sp,x8","unproven_stack_base"),
        "w_origin": ("mov x8,sp\nmov w8,w8\nmov sp,x8","unproven_stack_base"),
        "lost_origin": ("mov x8,sp\nbl leaf\nmov sp,x8","unproven_stack_base"),
        "mixed_origin": ("mov x8,sp\ncbz x0,1f\nadd x8,sp,#16\n1: mov sp,x8","unproven_stack_base"),
        "loop_loss": ("mov x8,sp\n1: mov sp,x8\nmov x8,x0\ncbnz x0,1b","unproven_stack_base"),
        "misaligned": ("add sp,x29,#1","unaligned_stack_adjustment"),
        "above_entry": ("add sp,x29,#48","stack_above_entry"),
    }
    program = cli.function("leaf","ret")
    for name,(body,_) in rejected.items():
        program += cli.function(name,prefix+body+suffix)
    for name, body in {**ok, **bad}.items():
        program += cli.function(name, prefix + body + suffix)
    program += cli.function("caller", "str x30,[sp,#-16]!\nbl after_call\nldr x30,[sp],#16\nret")
    link("frame_aliases", program)
    rows = {r["symbol"]: r for r in cli.export("frame_aliases", "frame-out", 3)}
    for name in (*ok, "caller"):
        assert "source" in rows[name], rows[name]
    for name, operation in (("aligned_mask", "&"), ("negative_mask", "&"), ("xor_low", "^")):
        source = (cli.root/"frame-out"/rows[name]["source"]).read_text()
        assert f"s.sp = s.x8 {operation} " in source, source
    for name in bad:
        assert rows[name].get("refused") == "preserved_register_modified", rows[name]
    for name,(_,reason) in rejected.items():
        assert rows[name].get("refused") == reason, rows[name]
    print("Frame aliases:", len(ok)+1, "accepted,", len(bad)+len(rejected), "rejected")


def sealed_reads():
    # Use a local label so ADR is resolved by the assembler even in ET_REL.
    # The integer zero and the relative address of the first word have the
    # same bits there, but must never be interchangeable at a merge.
    cases = {
        "merged": "cbz x0,1f\nadr x8,.Lleaf+4\nsub x8,x8,#4\nb 2f\n1: adr x8,.Lleaf\n2: mov x30,x8\nblr x30",
        "mixed_base": "cbz x0,1f\nadr x8,.Lleaf\nb 2f\n1: mov x8,#0\n2: blr x8",
        "as_index": "adr x8,.Lleaf\nldr x7,[sp,x8]\nblr x8",
        "lost_base": "adr x8,.Lleaf\nmov w8,w8\nblr x8",
        "selected": "adr x8,.Lleaf\ncmp xzr,xzr\ncsel x8,x8,x0,eq\nblr x8",
        "compare_zero": "adr x8,.Lleaf\ncmp x0,#0\ncsel x8,x8,x1,cs\nblr x8",
        "edge_taken": "adr x8,.Lleaf\ncmp x0,x1\nb.eq 1f\nb 2f\n1: csel x8,x8,x1,eq\n2: blr x8",
        "edge_fallthrough": "adr x8,.Lleaf\ncmp x0,x1\nb.hi 1f\ncsel x8,x1,x8,hi\n1: blr x8",
        "edge_parallel": "adr x8,.Lleaf\ncmp x0,x1\nb.eq 1f\n1: csel x8,x8,x1,eq\nblr x8",
        "edge_clobber": "adr x8,.Lleaf\ncmp x0,x1\nb.ne 1f\ncmp x0,#1\ncsel x8,x8,x1,eq\n1: blr x8",
        "compare_min": "adr x8,.Lleaf\nmov x9,#0x8000000000000000\ncmp x0,x9\ncsel x8,x8,x1,ge\nblr x8",
        "compare_near": "adr x8,.Lleaf\nmov x9,#0x8000000000000001\ncmp x0,x9\ncsel x8,x8,x1,ge\nblr x8",
        "compare_fallback": "adr x8,.Lleaf\ntst x1,x1\nccmp x0,#0,#2,eq\ncsel x8,x8,x1,cs\nblr x8",
        "compare_conflict": "adr x8,.Lleaf\ntst x1,x1\nccmp x0,#0,#0,eq\ncsel x8,x8,x1,cs\nblr x8",
        "difference_zero": "adr x8,.Lleaf\ncmp x0,x1\nb.ne 1f\ncsel x8,x8,x1,cs\nblr x8\n1: nop",
        "sum_zero": "adr x8,.Lleaf\ncmn x0,x1\nb.ne 1f\ncsel x8,x8,x1,cs\nblr x8\n1: nop",
        "sum_negative": "adr x8,.Lleaf\ncmn w0,w1\nb.pl 1f\ncsel x8,x8,x1,ne\nblr x8\n1: nop",
        "fallback_negative": ("adr x8,.Lleaf\ncmp w2,#0\nccmp w0,w1,#12,eq\nb.pl 1f\n"
                              "csel x8,x8,x1,ne\nblr x8\n1: nop"),
        "masked_sign": "adr x8,.Lleaf\ntst x0,#255\ncsel x8,x8,x1,pl\nblr x8",
        "cleared_carry": "adr x8,.Lleaf\nands xzr,x0,x1\ncsel x8,x1,x8,cs\nblr x8",
        "forced_sign": "adr x8,.Lleaf\nmov x9,#0x8000000000000001\nbics xzr,x9,x1,lsr #1\ncsel x8,x8,x0,mi\nblr x8",
        "equal_relative": "adr x8,.Lleaf\nadr x9,.Lleaf\ntst x0,x1\ncsel x8,x8,x9,eq\nblr x8",
        "increment_relative": "adr x8,.Lleaf-1\ntst x0,#255\ncsinc x8,x1,x8,mi\nblr x8",
        "inverted_relative": "adr x8,.Lleaf\ntst x0,#255\ncsinv x8,x1,x8,mi\nmvn x8,x8\nblr x8",
        "narrow_relative": "adr x8,.Lleaf\ntst x0,#255\ncsel w8,w8,w1,pl\nblr x8",
        "mixed_select": "adr x8,.Lleaf\nmov x9,#0\ntst x0,x1\ncsel x8,x8,x9,eq\nblr x8",
        "variable_sign": "adr x8,.Lleaf\nmov x9,#0x8000000000000001\nbics xzr,x9,x1,asr #1\ncsel x8,x8,x0,mi\nblr x8",
        "vector": "adr x8,.Lleaf\nfmov d0,x8\nfmov x9,d0\nblr x9",
        "unavailable": "adr x8,.Lleaf\nldr x8,[sp,x4]\nblr x8",
    }
    # Only the low byte of X8 is unknown. Masking bit 8 yields zero in X9,
    # while masking bit 7 leaves both local call targets possible.
    for name, mask in (("disjoint_masks", 0x100), ("overlapping_masks", 0x80)):
        cases[name] = (f"and x8,x1,#255\nand x9,x8,#{mask}\ntst x9,x9\n"
                       "adr x10,.Lleaf\nadr x11,.Lother\ncsel x10,x10,x11,eq\nblr x10")
    program = cli.function("leaf", ".Lleaf: ret")
    for name, body in cases.items():
        # Read the saved link through a computed stack index, then replace
        # the same register with an indirect call target.
        program += cli.function(name, "str x30,[sp,#-16]!\nmov x8,#0\nldr x7,[sp,x8]\n"
                                + body + "\nldr x30,[sp],#16\nret")
    program += cli.function("other", ".Lother: nop\nret")
    link("sealed", program)
    for fixed in (True, False):
        rows = cli.export("sealed" if fixed else "sealed.o", "sealed-" + str(fixed), 3)
        by_name = {row["symbol"]: row for row in rows}
        for name in cases:
            reason = None
            if name in ("mixed_base", "unavailable", "mixed_select", "variable_sign",
                        "sum_zero", "fallback_negative", "compare_near", "compare_conflict",
                        "edge_parallel", "edge_clobber", "overlapping_masks") or (
                    not fixed and name in ("vector", "lost_base", "inverted_relative", "narrow_relative")):
                reason = "unproven_register_target"
            if name == "as_index" and not fixed:
                reason = "unproven_stack_index"
            row = by_name[name]
            assert row.get("refused") == reason and ("source" in row) == (reason is None), row
        for target in ("leaf", "other"):
            assert "source" in by_name[target], by_name[target]
        output = cli.root / ("sealed-" + str(fixed))
        source = (output / by_name["disjoint_masks"]["source"]).read_text()
        assert by_name["leaf"]["id"] + "(s);" in source, source
        assert by_name["other"]["id"] + "(s);" not in source, source
    print("Sealed register SSA: fixed and movable", len(cases))


def register_jumps():
    # Fallthrough reaches the first BR before the other arm splits the block.
    # Replay must account for both definitions even after the first tail proof.
    split = """cbz x0,1f
adr x8,leaf
2: nop
br x8
1: adr x8,OTHER
adr x9,2b
br x9"""
    cases = {
        "two_cuts": ("cbz x0,1f\nadr x8,leaf\n2: nop\n3: nop\nbr x8\n"
                     "1: adr x8,leaf\nadr x9,4f\nbr x9\n4: cbz x1,3b\nb 2b", None),
        "two_cuts_conflict": ("cbz x0,1f\nadr x8,leaf\n2: nop\n3: nop\nbr x8\n"
                              "1: adr x8,second\nadr x9,4f\nbr x9\n4: cbz x1,2b\nb 3b", "unproven_register_target"),
        "split_conflict": (split.replace("OTHER", "second"), "unproven_register_target"),
        "split_same": (split.replace("OTHER", "leaf"), None),
        # Rt=8 is a prefetch operation code, not an X8 definition.
        "hint_target": ("adr x8,leaf\nprfm plil1keep,[sp,x1]\nbr x8", None),
        "hint_unknown": ("prfm plil1keep,[sp,x1]\nbr x8", "unproven_register_target"),
        # The second incoming target must not trigger speculative decoding.
        "split_invalid": (split.replace("OTHER", "3f").replace("adr x8,leaf", "adr x8,4f")
                          + "\n3: .inst 0xffffffff\n4: ret", "unproven_register_target"),
        "no_exit": ("adr x8,.\nbr x8", "no_proven_return"),
        "unaligned": ("adr x8,.+1\nbr x8", "misaligned_target"),
        "unknown": ("br x0", "unproven_register_target"),
        "dirty_tail": ("sub sp,sp,#16\nadr x8,leaf\nbr x8", "unbalanced_stack"),
        "inside_leaf": ("adr x8,leaf+4\nbr x8", "external_target"),
        "revealed_bad": ("adr x8,1f\nbr x8\nret\n1: .inst 0xffffffff", "unknown_encoding"),
        "lost_loop": ("adr x8,1f\n2: br x8\n1: mov x8,x0\ncbnz x1,2b\nret",
                      "unproven_register_target"),
    }
    program = cli.function("leaf", "nop\nret") + cli.function("second", "ret")
    program += "".join(cli.function(key, body) for key, (body, _) in cases.items())
    link("jumps", program)
    rows = {r["symbol"]: r for r in cli.export("jumps", "jumps-out", 3)}
    for key, (_, reason) in cases.items():
        assert rows[key].get("refused") == reason, rows[key]
    hint = (cli.root / "jumps-out" / rows["hint_target"]["source"]).read_text()
    assert hint.index("s.prefetch(s.sp + s.x1, 8);") < hint.index("return function_0(s);")
    source = (cli.root / "jumps-out" / rows["split_same"]["source"]).read_text()
    assert "return function_0(s);" in source
    print("Register jumps: split joins, loop invalidation, tail and target checks", len(cases))


def synchronous_traps():
    # Select an entry in the same static image. Both fault paths must
    # terminate before the following instruction. No guest core files.
    setup = """.text
.global _start, bad, mixed, debug_entry, debug_mixed
_start:
    mov x0,#0
    bl choose
    mov x8,#93
    svc #0
mixed:
    mov x0,#1
    b choose
bad:
    b stop
debug_entry:
    b breakpoint_stop
debug_mixed:
    mov x0,#1
    b breakpoint_choose
"""
    body = cli.function("choose", "cbz x0,1f\nudf #65535\n1: mov x0,#42\nret")
    body += cli.function("stop", "udf #0\nmov x8,#93\nsvc #0")
    body += cli.function("breakpoint_choose", "cbz x0,1f\nbrk #65535\n1: mov x0,#43\nret")
    body += cli.function("breakpoint_stop", "brk #4660\nmov x8,#93\nsvc #0")
    for big in linked_orders():
        trap_order(setup+body, big)


def trap_order(program, big):
    order = "be" if big else "le"
    emulator = "qemu-aarch64_be" if big else "qemu-aarch64"
    cpus = ["cortex-a53","max"]
    link("trap", program, big=big)
    folder = "trap-"+order
    rows = cli.export("trap", folder)
    assert [r["symbol"] for r in rows] == [
        "choose", "stop", "breakpoint_choose", "breakpoint_stop"]
    assert not any("scalar_projection" in r for r in rows)
    for cpu in cpus:
        cli.call(emulator,"-cpu",cpu,"trap",code=42)
    step = "-one-insn-per-tb" if "-one-insn-per-tb" in cli.call(emulator,"-help") else "-singlestep"
    version = cli.call(emulator,"--version").splitlines()[0]
    probes = []
    for entry, symbol, offset, word, expected in (
            ("bad","stop",0,0,signal.SIGILL),
            ("mixed","choose",4,0xffff,signal.SIGILL),
            ("debug_entry","breakpoint_stop",0,0xd4224680,signal.SIGTRAP),
            ("debug_mixed","breakpoint_choose",4,0xd43fffe0,signal.SIGTRAP)):
        cli.call("aarch64-linux-gnu-ld", "-EB" if big else "-EL", "-static", "-Ttext=0x400000",
                 "-e", entry, "-o", entry, "trap.o")
        pc = cli.verify_instruction(entry,symbol,offset,word)
        for cpu in cpus:
            result = cli.trace_fault(emulator,cpu,step,entry,pc)
            assert result.returncode == -expected, (entry,cpu,result)
        runtime = dict(environment="linux-user",version=version,cpus=cpus,
                       observed=["fault_pc","signal"])
        probes.append(dict(probe=f"{symbol}+{offset}",word=word,disabled=None,byte_order=order,
                           executions=1,oracle="qemu",runtime=runtime,signal=expected.name))
    host = """
using u32 = unsigned;
using u64 = unsigned long long;
struct RegisterState {
    u64 x0 = 0;
    [[noreturn]] void undefined_instruction(u32 imm) { throw imm; }
    struct Breakpoint { u32 comment; };
    [[noreturn]] void software_breakpoint(u32 imm) { throw Breakpoint{imm}; }
};
"""
    host += "\n".join((cli.root/folder/r["source"]).read_text() for r in rows)
    host += """
int main() {
    RegisterState s;
    function_0(s);
    if (s.x0 != 42) return 1;
    s.x0 = 1;
    try { function_0(s); return 2; }
    catch (unsigned imm) { if (imm != 65535 || s.x0 != 1) return 3; }
    try { function_1(s); return 4; }
    catch (unsigned imm) { if (imm || s.x0 != 1) return 5; }
    s.x0 = 0;
    function_2(s);
    if (s.x0 != 43) return 6;
    s.x0 = 1;
    try { function_2(s); return 7; }
    catch (RegisterState::Breakpoint b) { if (b.comment != 65535 || s.x0 != 1) return 8; }
    try { function_3(s); return 9; }
    catch (RegisterState::Breakpoint b) { if (b.comment != 4660 || s.x0 != 1) return 10; }
}
"""
    (cli.root/"trap.cc").write_text(host)
    cli.call("ccache",sys.argv[2],"-std=c++20","-c","trap.cc","-o","trap-host.o")
    cli.call(sys.argv[2],"trap-host.o","-o","trap-host")
    cli.call(cli.root/"trap-host")
    if os.environ.get("ABCD_ARM64_EVIDENCE"):
        cli.write_evidence("traps",order,probes)


def refusals():
    safe = "str x30,[sp,#-16]!\nbl leaf\nldr x30,[sp],#16\nret"
    cases = {
        "zero": ("stp x29,xzr,[sp,#-16]!\nmov x29,sp\nbl leaf\nldp x29,x30,[sp],#16\nret", "ret"),
        "overwrite": ("stp x29,x30,[sp,#-16]!\nstr x0,[sp,#8]\nbl leaf\nldp x29,x30,[sp],#16\nret", "ret"),
        "wrong": ("sub sp,sp,#32\nstr x30,[sp,#8]\nstr x0,[sp,#16]\nbl leaf\nldr x30,[sp,#16]\nadd sp,sp,#32\nret", "ret"),
        "after": (safe.replace("\nret", "\nmov x30,x0\nret"), "ret"),
        "fault": (safe, "udf #31\nret"),
        "fault_cycle": ("cbnz x0,1f\nudf #1\n1: "+safe, safe.replace("leaf","caller")),
        "cycle": (safe, safe.replace("leaf","caller")),
        # A base path in one member cannot release an unconditional self-call
        # in another. Neither call order may publish a partial proof.
        "partial": ("cbz x0,1f\n"+safe+"\n1: ret",safe.replace("bl leaf","bl leaf\nbl caller")),
        "dirty_cycle": ("cbz x0,1f\n"+safe+"\n1: ret",
                        "str x0,[x1]\n"+safe.replace("leaf","caller")),
        "broken_cycle": ("cbz x0,1f\n"+safe+"\n1: ret",
                         "mov x19,x0\n"+safe.replace("leaf","caller")),
        "tail_cycle": ("b leaf","b caller"),
        "nonstack": (safe, "str x0,[x1]\nret"),
        "caller_area": (safe,"str x0,[sp]\nret"),
        "straddle": (safe,"sub sp,sp,#16\nstp x0,x1,[sp,#8]\nadd sp,sp,#16\nret"),
        "post": (safe,"str x0,[sp],#-16\nadd sp,sp,#16\nret"),
        "pre": (safe,"sub sp,sp,#16\nstr x0,[sp,#16]!\nret"),
        "atomic": (safe,"stlr x0,[x1]\nret"),
        "self": ("str x30,[sp,#-16]!\nbl caller\nldr x30,[sp],#16\nret", "ret"),
        "interior": ("str x30,[sp,#-16]!\nbl leaf+4\nldr x30,[sp],#16\nret", "nop\nret"),
        "lostindex": ("str x30,[sp,#-16]!\nmov x2,#8\nbl leaf\nldr x0,[sp,x2]\nldr x30,[sp],#16\nret","mov x2,#1\nret"),
        "indexed": (safe,"mov x2,#0\nstr x0,[sp,x2]\nret"),
        "terminal": ("str x30,[sp,#-16]!\nbl leaf", "ret"),
        "link": ("bl leaf\nret", "ret"),
        "bad_leaf": ("str x30,[sp,#-16]!\nbl leaf\nldr x30,[sp],#16\nret", "br x0"),
    }
    unknown = {
        "unbound": "blr x8",
        "float_alias": "adr x8,leaf\nfmov x8,d8\nblr x8",
        "alias_write": "adr x8,leaf\nmov w8,w0\nblr x8",
        "merge": "adr x8,leaf\ncbz x0,1f\nadr x8,caller\n1: blr x8",
        "loop_loss": "adr x8,leaf\n1: blr x8\ncbnz x0,1b",
        "call_loss": "adr x8,leaf\nbl leaf\nblr x8",
        "pair_loss": "adr x8,leaf\nldp x7,x8,[x0]\nblr x8",
        "base_loss": "adr x8,leaf\nldr x7,[x8],#8\nblr x8",
        "status_loss": "adr x8,leaf\nstxr w8,x1,[x0]\nblr x8",
    }
    for key, body in unknown.items():
        cases[key] = (safe.replace("bl leaf", body), "ret")
    cases["register_interior"] = (safe.replace("bl leaf","adr x8,leaf+4\nblr x8"), "nop\nret")
    cases["register_cycle"] = (safe.replace("bl leaf","adr x8,caller\nblr x8"), "ret")
    program = ".text\n.global _start\n_start:\nret\n"
    for key, (caller, leaf) in cases.items():
        for role, body in (("caller",caller),("leaf",leaf)):
            body = body.replace("caller",key+"_caller").replace("leaf",key+"_leaf")
            program += cli.function(key+"_"+role,body)
    program += cli.function("raised",safe.replace("leaf","above"))
    program += cli.function("above","str x30,[sp,#-16]!\nadd sp,sp,#32\nbl lower\nsub sp,sp,#32\nldr x30,[sp],#16\nret")
    program += cli.function("lower","str x0,[sp,#-16]!\nadd sp,sp,#16\nret")
    program += cli.function("diamond",safe.replace("bl leaf","cbz x0,1f\nbl left\nb 2f\n1: bl right\n2:"))
    for name in ("left","right"):
        program += cli.function(name,safe.replace("leaf","nonstack_leaf"))
    # X19 preserves the incoming X3 address. X8 also starts as X3 but the
    # ABI gives no guarantee that its value survives the same call.
    program += cli.function("copied_base", """stp x19,x30,[sp,#-16]!
mov x19,x3
mov x8,x3
bl private_leaf
ldr x0,[x19]
ldr x1,[x8]
ldp x19,x30,[sp],#16
ret""")
    program += cli.function("private_leaf", "ret")
    link("negative",program)
    rows = cli.export("negative","negative-out",3)
    by_name = {r["symbol"]:r for r in rows}
    copied = by_name["copied_base"]
    assert copied.get("address_inputs") == [
        dict(register=3, read=True, write=False, indexed=False)], copied
    text = (cli.root/"negative-out"/copied["source"]).read_text()
    assert "load_le<64>(address3," in text and "load_le<64>(s.x8," in text, text
    for key in cases:
        entry = by_name[key+"_caller"]
        assert "refused" in entry and "source" not in entry, entry
    for key in unknown:
        assert by_name[key+"_caller"]["refused"] == "unproven_register_target", by_name[key+"_caller"]
    for key in ("partial","dirty_cycle","broken_cycle","tail_cycle"):
        assert "refused" in by_name[key+"_leaf"], by_name[key+"_leaf"]
    assert "source" in by_name["fault_leaf"]
    for site in ("fault_caller", "fault_cycle_caller", "fault_cycle_leaf"):
        assert by_name[site]["refused"] == "unproven_callee", by_name[site]
    assert by_name["register_cycle_caller"]["refused"] == "unproven_callee"
    assert by_name["register_interior_caller"]["refused"] == "unresolved_call_target"
    assert by_name["interior_caller"]["refused"] == "unresolved_call_target"
    assert by_name["lostindex_caller"]["refused"] == "unproven_stack_index"
    assert by_name["indexed_caller"]["refused"] == "unproven_callee"
    assert by_name["terminal_caller"]["refused"] == "fallthrough_outside"
    assert by_name["link_caller"]["refused"] == "link_register_modified"
    assert by_name["self_caller"]["refused"] == "unproven_callee"
    for key in ("nonstack","atomic","caller_area","straddle","post","pre"):
        assert "source" in by_name[key+"_leaf"]
        assert by_name[key+"_caller"]["refused"] == "unproven_callee"
    assert by_name["above"]["refused"] == "stack_above_entry"
    assert "source" in by_name["lower"]
    for key in ("raised","diamond","left","right"):
        assert by_name[key]["refused"] == "unproven_callee"
    print("Rejected unsafe call paths:", len(cases)+4)


if __name__ == "__main__":
    cli.cli = Path(sys.argv[1]).resolve()
    for tool in ("ccache","aarch64-linux-gnu-gcc","aarch64-linux-gnu-ld","qemu-aarch64"):
        if not shutil.which(tool):
            print("missing", tool)
            sys.exit(77)
    with tempfile.TemporaryDirectory() as work:
        cli.root = Path(work)
        pointer_execution.verify(sys.argv[2])
        link_execution.verify(sys.argv[2])
        authenticated_branch_execution.verify(sys.argv[2])
        execute()
        scalar_tails()
        relative_addresses()
        relocatable(False)
        relocatable(True)
        relocatable(False, True)
        relocatable(True, True)
        relocatable(False, True, True)
        dynamic_images()
        with tempfile.TemporaryDirectory(dir=work) as indirect:
            cli.root = Path(indirect)
            dynamic_images(True)
        cli.root = Path(work)
        pie_entry_ranges(False)
        pie_entry_ranges(True)
        tail_entry_ranges(False)
        tail_entry_ranges(True)
        register_entry_ranges(False)
        register_entry_ranges(True)
        execution_windows(False)
        execution_windows(True)
        sparse_offsets(False)
        sparse_offsets(True)
        entry_ranges(False)
        entry_ranges(True)
        frame_ranges(False)
        frame_ranges(True)
        exception_sites(False)
        exception_sites(True)
        cleanup_execution(False)
        cleanup_execution(True)
        dynamic_symbols()
        packed_images(False)
        packed_images(True)
        relocation_boundaries()
        frame_aliases()
        for big in linked_orders():
            masked_stack(big)
        sealed_reads()
        register_jumps()
        synchronous_traps()
        refusals()
