# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Generated MOPS stage callbacks and complete small-block guest sequences."""
import os
import re
import shutil
import signal
import struct
import subprocess

import elf_cli as cli


ACTIONS = ("copy_forward", "move_bytes", "fill_bytes", "fill_tagged")
STAGES = ("prologue", "main", "epilogue")


def forms():
    for kind, prefix in enumerate(("cpyf", "cpy", "set", "setg")):
        copy = kind < 2
        for options in range(16 if copy else 4):
            suffix = (("","wt","rt","t")[options & 3] +
                      ("","wn","rn","n")[options >> 2]) if copy else ("","t","n","tn")[options]
            operands = "[x0]!,[x2]!,x1!" if copy else "[x0]!,x1!,x2"
            for step, stage in enumerate("pme"):
                base = (0x19020420,0x1d020420,0x19c20420,0x1dc20420)[kind]
                word = base | (step << (22 if copy else 14)) | (options << 12)
                yield word, prefix+stage+suffix+" "+operands, kind, step, options


def guest(cases, trials, big, emulator):
    # Independent register and byte snapshots at the end of each complete
    # sequence. No assumptions about how much work a particular stage does.
    lines = [".text", ".global _start", "_start:", "adr x10, samples"]
    for index, dst, count, src in trials:
        lines += [f"add x0,x10,#{dst}", f"mov x1,#{count}",
                  f"add x2,x10,#{src}" if index < 96 else f"mov x2,#{src}",
                  "cmp x1,x1"]
        lines += [f".inst {word:#x}" for word,*_ in cases[index:index+3]]
        lines += ["mrs x3,nzcv", "sub x0,x0,x10"]
        if index < 96:
            lines.append("sub x2,x2,x10")
        lines += ["stp x0,x1,[x10,#96]", "stp x2,x3,[x10,#112]", "add x10,x10,#128"]
    lines += ["mov x0,#1", "adr x1,samples", f"mov x2,#{128*len(trials)}",
              "mov x8,#64", "svc #0", "mov x0,#0", "mov x8,#93", "svc #0",
              ".data", ".balign 16", "samples:", f".rept {len(trials)}",
              ".byte "+",".join(str(i+1) for i in range(96)), ".zero 32", ".endr"]
    cli.assemble("bulk_guest", "\n".join(lines)+"\n", big=big)
    cli.call("aarch64-linux-gnu-ld", "-EB" if big else "-EL", "-static", "-o", "bulk_guest", "bulk_guest.o")
    run = subprocess.run([emulator, "-cpu", "max", "bulk_guest"],
                         cwd=cli.root, capture_output=True)
    if run.returncode == -signal.SIGILL:
        print("MOPS guest sequence unavailable, callback checks only")
        return None
    run.check_returncode()
    assert len(run.stdout) == len(trials)*128
    return run.stdout


def stage_guest(cases, big, emulator):
    # QEMU's forward option A on aligned pages leaves a negative count.
    # Two pages plus a granule make *every* stage consume data. Keep the
    # three words adjacent and observe the next PC instead of inserting
    # guest instrumentation that would break the architectural sequence.
    lines = [".text", ".global _start", "_start:", "adr x10,samples"]
    for i in range(0, len(cases), 3):
        lines += ["add x0,x10,#12288", "mov x1,#8208",
                  "mov x2,x10" if i < 96 else "mov x2,#421", "cmp x1,x1",
                  f"trial{i}:"]
        lines += [f".inst {word:#x}" for word,*_ in cases[i:i+3]]
        lines.append("add x10,x10,#24576")
    lines += ["adr x1,samples", f"mov x2,#{24576*(len(cases)//3)}", "mov x8,#64",
              "1: mov x0,#1", "svc #0", "cmp x0,#0", "b.le 2f", "add x1,x1,x0",
              "subs x2,x2,x0", "b.ne 1b", "mov x0,#0", "2: mov x8,#93", "svc #0",
              ".data", ".balign 4096", "samples:", f".rept {len(cases)//3}",
              ".rept 48", ".byte "+",".join(str(i) for i in range(256)),
              ".endr", ".zero 12288", ".endr"]
    cli.assemble("stages", "\n".join(lines)+"\n", big=big)
    cli.call("aarch64-linux-gnu-ld", "-EB" if big else "-EL", "-static", "-Ttext=0x400000", "-o", "stages", "stages.o")
    step = "-one-insn-per-tb" if "-one-insn-per-tb" in cli.call(
        emulator, "-help") else "-singlestep"
    memory = subprocess.check_output([emulator, "-cpu", "max", step, "-d", "cpu",
                                      "-D", "stages.trace", "stages"], cwd=cli.root)
    assert len(memory) == 24576*(len(cases)//3)
    labels = {name:int(pc,16) for pc,_,name in (line.split() for line in
              cli.call("aarch64-linux-gnu-nm", "--defined-only", "stages").splitlines())}
    cli.call("aarch64-linux-gnu-objcopy", "-O", "binary", "-j", ".text", "stages", "linked.bin")
    text = (cli.root/"linked.bin").read_bytes()
    snapshots = {}
    for block in (cli.root/"stages.trace").read_text().split("PC=")[1:]:
        pc = int(block.split()[0],16)
        regs = {k:int(v,16) for k,v in re.findall(r"\b(X00|X01|X02|X10|PSTATE)=([0-9a-fA-F]+)",block)}
        snapshots.setdefault(pc,[]).append(regs)
    result = bytearray()
    for i in range(0,len(cases),3):
        start = labels[f"trial{i}"]
        offset = i//3*24576
        base = labels["samples"] + offset
        assert struct.unpack_from("<3I",text,start-0x400000) == tuple(x[0] for x in cases[i:i+3])
        remaining = []
        for pc in range(start,start+16,4):
            [regs] = snapshots[pc]
            assert regs["X10"] == base
            remaining.append(regs["X01"])
            if pc != start:
                result += struct.pack("<4Q",regs["X00"]-base,regs["X01"],
                                      regs["X02"]-(base if i<96 else 0),
                                      regs["PSTATE"] & 0xf0000000)
        assert len(set(remaining)) == 4, (i,remaining)
        result += memory[offset:offset+24576]
    return result


def host(cases, rows, trials, compiler, folder):
    # A small-block target model. Fault mode mutates the reference operands
    # before throwing, including on main and epilogue entered independently.
    code = r"""
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
using u64 = unsigned long long;
struct RegisterState {
    unsigned char bytes[24576];
    bool pages = false;
    u64 x0, x1, x2, nzcv = 0x60000000;
    int stage = 0;
    int fault = -1;
    void apply(int kind, int step, unsigned options, u64& d, u64& n, u64& s) {
        if (fault >= 0) {
            if (fault != (kind*3+step)*16+int(options)) std::abort();
            d += 16; n -= 16;
            if (kind < 2) s += 16;
            throw 1;
        }
        if (stage++ != step) std::abort();
        if (pages) {
            const u64 chunk = step == 2 ? 16 : 4096;
            if (!step) {
                nzcv = 0;
                d += n;
                if (kind < 2) s += n;
                n = -n;
            }
            if (kind < 2) std::memcpy(bytes+(d+n),bytes+(s+n),chunk);
            else std::memset(bytes+(d+n),int(s & 255),chunk);
            n += chunk;
            return;
        }
        if (step) return;
        nzcv = 0;
        if (kind < 2) {
            const bool backward = kind == 1 && d > s && d-s < n;
            std::memmove(bytes+d, bytes+s, n);
            if (!backward) { d += n; s += n; }
        } else {
            std::memset(bytes+d, int(s & 255), n);
            d += n;
        }
        n = 0;
    }
"""
    for kind, action in enumerate(ACTIONS):
        for step, stage in enumerate(STAGES):
            args = "u64& s, bool rt, bool rn, bool wt, bool wn" if kind < 2 else "u64 s, bool wt, bool wn"
            opts = "wt+2*rt+4*wn+8*rn" if kind < 2 else "wt+2*wn"
            code += (f"void {action}_{stage}(u64& d, u64& n, {args}) {{"
                     f"apply({kind},{step},{opts},d,n,s);}}\n")
    code += "};\n"
    for row in rows:
        code += (cli.root/folder/row["source"]).read_text()+"\n"
    code += "int main(){\n"
    for (_,_,kind,step,options), row in zip(cases,rows):
        code += ("{RegisterState s{}; s.x1=32; s.x2=48;"
                 f"s.fault={(kind*3+step)*16+options};"
                 f"try{{{row['id']}(s);std::abort();}}catch(int){{}}"
                 f"if(s.x0!=16 || s.x1!=16 || s.x2!={64 if kind<2 else 48}) std::abort();}}\n")
    for index, dst, count, src in trials:
        code += ("{RegisterState s{};for(int i=0;i<96;++i)s.bytes[i]=i+1;"
                 f"s.x0={dst};s.x1={count};s.x2={src};")
        code += "".join(f"{row['id']}(s);" for row in rows[index:index+3])
        code += """if(s.stage!=3)std::abort();
        std::fwrite(s.bytes,1,96,stdout);
        for(auto v:{s.x0,s.x1,s.x2,s.nzcv})
            for(int i=0;i<8;++i)std::putchar(int(v>>(8*i))&255);
        }\n"""
    for i in range(0,len(rows),3):
        code += ("{RegisterState s{};s.pages=true;s.x0=12288;s.x1=8208;"
                 f"s.x2={0 if i<96 else 421};"
                 "for(int k=0;k<12288;++k)s.bytes[k]=k&255;")
        for row in rows[i:i+3]:
            code += (f"{row['id']}(s);"
                     "for(auto v:{s.x0,s.x1,s.x2,s.nzcv})"
                     "for(int j=0;j<8;++j)std::putchar(int(v>>(8*j))&255);")
        code += "if(s.stage!=3)std::abort();std::fwrite(s.bytes,1,sizeof s.bytes,stdout);}\n"
    (cli.root/"bulk.cc").write_text(code+"}\n")
    cli.call("ccache",compiler,"-std=c++20","-c","bulk.cc","-o","bulk_host.o")
    cli.call(compiler,"bulk_host.o","-o","bulk_host")
    return subprocess.check_output([cli.root/"bulk_host"], cwd=cli.root)


def verify_progress():
    # An old constant in a progress register cannot prove a stack index.
    # The fill value is only read, so it does retain the same proof.
    probes = []
    for kind, base in enumerate((0x19000000,0x1d000000,0x19c00000,0x1dc00000)):
        def stage(d,n,s):
            return f".inst {base | 0x400 | d | (n<<5) | (s<<16):#x}"
        for registers in ((18,1,2),(0,18,2),(0,1,18)):
            failure = None if kind >= 2 and registers[2] == 18 else "platform_register_modified"
            probes.append((stage(*registers), failure))
        for reg in (0,1,2):
            body = (f"sub sp,sp,#16\nmov x{reg},#8\n"+stage(0,1,2)+
                    f"\nldr x4,[sp,x{reg}]\nadd sp,sp,#16")
            probes.append((body,None if kind >= 2 and reg == 2 else "unproven_stack_index"))
        if kind >= 2:
            probes.append((stage(0,1,31),None))
        probes.append((stage(0,19,2),"preserved_register_modified"))
    cli.assemble("progress", "".join(cli.function(f"progress{i}", body+"\nret")
                                     for i,(body,_) in enumerate(probes)))
    rows = cli.export("progress.o","progress-out",3,profile="arm64+mops+mte")
    assert len(rows) == len(probes)
    for (body, expected),row in zip(probes,rows):
        assert row.get("refused") == expected, (body,row)
        if expected is None:
            assert "source" in row


def verify(compiler):
    verify_progress()
    cases = list(forms())
    assert len(cases) == 120
    cli.check_assembler(cases, "armv8.8-a+mops+memtag")
    for big, emulator in ((False, "qemu-aarch64"), (True, "qemu-aarch64_be")):
        if not shutil.which(emulator) and not os.environ.get("ABCD_ARM64_EVIDENCE"):
            print("missing", emulator)
            continue
        verify_order(cases, compiler, big, emulator)


def verify_order(cases, compiler, big, emulator):
    order = "be" if big else "le"
    folder = "bulk-" + order
    program = "".join(cli.function(f"bulk{i}", f".inst {word:#x}\nret")
                      for i,(word,*_) in enumerate(cases))
    cli.assemble("bulk", program, big=big)
    off = cli.export("bulk.o", folder+"-off", 3, profile="arm64+mte")
    assert len(off) == 120 and all(row.get("refused") == "requires_mops" for row in off)
    rows = cli.export("bulk.o", folder, profile="arm64+mops+mte")
    assert [r["symbol"] for r in rows] == [f"bulk{i}" for i in range(120)]
    untagged = cli.export("bulk.o", folder+"-no-mte", 3, profile="arm64+mops")
    assert len(untagged) == len(rows)
    for row, base, (_, _, kind, _, _) in zip(rows, untagged, cases):
        assert row["symbol"] == base["symbol"]
        if kind == 3:
            assert base.get("refused") == "requires_mte" and "source" not in base
        else:
            assert "source" in base and "refused" not in base
    trials = []
    for i in range(0,len(cases),3):
        for count in (0,16,32):
            trials.append((i,64,count,0 if i < 96 else 0x1a5))
        if 48 <= i < 96:
            trials.append((i,16,32,0))
    actual = host(cases, rows, trials, compiler, folder)
    expected = guest(cases, trials, big, emulator)
    cli.record_differential("bulk.o", rows, off, 1, oracle="callback")
    if expected is None and os.environ.get("ABCD_ARM64_EVIDENCE"):
        raise RuntimeError("MOPS stage evidence requires a QEMU CPU with FEAT_MOPS")
    if expected is not None:
        for i,trial in enumerate(trials):
            a = struct.unpack_from("<96s4Q", actual, i*128)
            b = struct.unpack_from(">96s4Q" if big else "<96s4Q", expected, i*128)
            assert a == b, (trial,a,b)
        print("MOPS complete QEMU sequences:",len(trials))
        pages = actual[len(expected):]
        reference = stage_guest(cases, big, emulator)
        assert len(pages) == len(reference)
        for offset in range(0,len(pages),24576+96):
            for stage in range(3):
                pos = offset+stage*32
                a,b = (struct.unpack_from("<4Q",data,pos) for data in (pages,reference))
                assert a == b, (offset//24672,stage,a,b)
            assert pages[offset+96:offset+24672] == reference[offset+96:offset+24672], offset
        print("MOPS QEMU stage snapshots:",len(cases))
        if os.environ.get("ABCD_ARM64_EVIDENCE"):
            runtime = dict(environment="linux-user", version=cli.call(emulator, "--version").splitlines()[0],
                           cpus=["max"], observed=["x0","x1","x2","nzcv","sequence_memory"])
            cli.write_evidence("stages", order, [
                dict(word=word, probe=f"trial{i-step}+{4*step}", executions=1,
                     byte_order=order, oracle="qemu", disabled=None, runtime=runtime,
                     mte_disabled=base.get("refused"))
                for i,((word,_,_,step,_),base) in enumerate(zip(cases, untagged))])
