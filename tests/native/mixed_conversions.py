# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Compare mixed scalar register conversions with equivalent guest sequences."""
import os
from pathlib import Path
import shutil
import struct
import subprocess

import elf_cli as cli


def variants():
    # The existing scalar guest moves the same raw input or result through X0.
    for kind, opcode in zip("npmza", (10, 18, 20, 22, 26)):
        for sign in "su":
            yield "fcvt"+kind+sign, opcode+(sign == "u"), True
    yield "scvtf", 28, False
    yield "ucvtf", 29, False


def probes():
    for mnemonic, code, to_integer in variants():
        for wide, integer in enumerate(("w0", "x0")):
            for fp, field, width in (("h0", 3, 16), ("s0", 0, 32), ("d0", 1, 64)):
                bits = 32 << wide
                if width == bits:
                    continue
                reference = (f"{mnemonic} {integer},{fp}\nfmov d0,x0" if to_integer else
                             f"fmov x0,d0\n{mnemonic} {fp},{integer}")
                base = 0x1e200000 | wide << 31 | field << 22 | code << 16
                for src in (0, 31):
                    yield base | src << 5 | 31, reference, bits if to_integer else width, src


HOST = r"""
#include <array>
#include <cstdio>
#include <cassert>
#include "abcd/arm64/floating.h"
using u32=unsigned;
using u64=unsigned long long;
struct RegisterState {
    std::array<std::array<u64,2>,32> vectors{};
    u64 fpcr=0, fpsr=1u<<27;
    bool merge=false;
    bool fp_merging() const { return merge; }
    void fp_trap(unsigned mask) { throw mask; }
};
"""


CHECK = r"""
void check(void (*run)(RegisterState&), unsigned bits, unsigned src, bool traps) {
    auto input=std::fopen("vectors","rb");
    assert(input);
    u64 x[5], ref[4];
    const auto mask=~0ull >> (64-bits);
    while(std::fread(x,8,5,input)==5) {
        assert(std::fread(ref,8,4,stdin)==4 && !ref[1]);
        for (bool merge : {false,true}) {
            RegisterState s;
            s.merge=merge;
            s.fpcr=x[3];
            s.vectors[31]={0x12345678abcdef90ull,~0ull};
            s.vectors[src][0]=x[0];
            auto expected=s.vectors;
            if(!merge) expected[31]={};
            expected[31][0]=(expected[31][0]&~mask)|(ref[0]&mask);
            run(s);
            assert(s.vectors==expected && s.fpsr==ref[3] && s.fpcr==x[3]);
        }
    }
    std::fclose(input);
    if(traps) {
        RegisterState s;
        s.merge=true;
        s.fpcr=1<<8;
        s.vectors[31]={42,53};
        s.vectors[src][0]=~0ull; // NaN at every input width.
        const auto old=s.vectors;
        try { run(s); assert(false); }
        catch(unsigned reason) { assert(reason==1 && s.vectors==old); }
    }
}
"""


def execute_original(cases, vectors, big):
    # Read lanes separately so a big-endian Q store cannot exchange them.
    # Match the existing scalar oracle's little-endian result records.
    driver = [".text", ".global _start", "_start:", "adr x20,results",
              "mov x23,#-1", "mov x24,#0x8000000"]
    for i,(*_,src) in enumerate(cases):
        driver.extend(["adr x21,inputs", f"mov x22,#{len(vectors)}", "1:",
                       "ldp x0,x1,[x21],#16", "ldp x2,x3,[x21],#16",
                       "fmov d0,x0", "fmov d31,x0" if src==31 else "fmov d31,x23",
                       "fmov v31.d[1],x23", "msr nzcv,x2", "msr fpcr,x3", "msr fpsr,x24",
                       "mrs x3,fpcr", f"bl mixed{i}", "mrs x6,nzcv", "mrs x7,fpsr",
                       "mrs x8,fpcr", "cmp x3,x8", "b.ne failed",
                       "fmov x4,d31", "fmov x5,v31.d[1]"])
        if not src:
            driver.extend(["fmov x8,d0", "cmp x0,x8", "b.ne failed"])
        if big:
            driver.extend(f"rev x{r},x{r}" for r in range(4,8))
        driver.extend(["stp x4,x5,[x20],#16", "stp x6,x7,[x20],#16",
                       "subs x22,x22,#1", "b.ne 1b"])
    size = len(vectors)*len(cases)*32
    driver.extend(["adr x1,results", f"ldr x2,={size}", "mov x8,#64",
                   "1: mov x0,#1", "svc #0", "cmp x0,#0", "b.le failed",
                   "add x1,x1,x0", "subs x2,x2,x0", "b.ne 1b",
                   "mov x0,#0", "b done", "failed: mov x0,#1", "done: mov x8,#93",
                   "svc #0", ".ltorg", ".balign 16", "inputs:", '.incbin "mixed-inputs"',
                   ".bss", ".balign 16", "results:", f".skip {size}"])
    fmt = struct.Struct(">4Q" if big else "<4Q")
    (cli.root/"mixed-inputs").write_bytes(b"".join(fmt.pack(*v[:4]) for v in vectors))
    cli.assemble("mixed_driver","\n".join(driver)+"\n",big=big)
    cli.call("aarch64-linux-gnu-ld","-EB" if big else "-EL","-static","-o","mixed-run",
             "mixed_driver.o","mixed.o")
    emulator = "qemu-aarch64_be" if big else "qemu-aarch64"
    actual = subprocess.check_output([emulator,"-cpu","max","mixed-run"],cwd=cli.root)
    expected = (cli.root/"expected").read_bytes()
    assert len(actual)==len(expected)==size
    if actual!=expected:
        offset = next(i for i in range(0,size,32) if actual[i:i+32]!=expected[i:i+32])
        case,index = divmod(offset//32,len(vectors))
        raise AssertionError((emulator,cases[case],vectors[index],
                              struct.unpack_from("<4Q",actual,offset),
                              struct.unpack_from("<4Q",expected,offset)))
    return cli.call(emulator,"--version").splitlines()[0]


def compare(compiler, forms, vectors, guest):
    cases = list(probes())
    assert len(set(word for word, *_ in cases)) == len(cases) == 96
    program = "".join(cli.function(f"mixed{i}", f".inst {word:#x}\nret")
                      for i, (word, *_) in enumerate(cases))
    cli.assemble("mixed",program)
    off = cli.export("mixed.o", "mixed-disabled", 3, profile="arm64+fp16+frintts+jscvt")
    assert len(off) == len(cases) and all(r.get("refused") == "requires_fprcvt" for r in off)
    rows = cli.export("mixed.o", "mixed-output", profile="arm64+fprcvt")
    assert [r["symbol"] for r in rows] == [f"mixed{i}" for i in range(len(cases))]
    code = HOST + "\n".join((cli.root/"mixed-output"/r["source"]).read_text() for r in rows)
    checks = []
    stride = len(vectors)*32
    with (cli.root/"expected").open("wb") as output:
        for row, (_, reference, bits, src) in zip(rows, cases):
            index = forms.index(reference)
            output.write(guest[index*stride:(index+1)*stride])
            traps = int(reference.startswith("fcvt"))
            checks.append(f"check({row['id']},{bits},{src},{traps});")
    (cli.root/"mixed.cc").write_text(code + CHECK + "\nint main(){\n" +
                                    "\n".join(checks) + "\nassert(std::getchar()==EOF);\n}\n")
    cli.call("ccache", compiler, "-std=c++20", "-I", str(Path(__file__).resolve().parents[2]/"include"),
             "-c", "mixed.cc", "-o", "mixed-host.o")
    cli.call(compiler, "mixed-host.o", "-o", "mixed-host")
    with (cli.root/"expected").open("rb") as data:
        subprocess.run([cli.root/"mixed-host"], cwd=cli.root, stdin=data, check=True)
    # AAPCS64 preserves the low 64 bits of V8..V15, even for H/S writes.
    words = [(word & ~31) | dst for word, *_ in cases for dst in (7, 8, 15, 16)]
    cli.assemble("mixed_bounds", "".join(
        cli.function(f"boundary{i}", f".inst {word:#x}\nret") for i, word in enumerate(words)))
    bounds = cli.export("mixed_bounds.o", "mixed-bounds", 3, profile="arm64+fprcvt")
    assert len(bounds) == len(words)
    for i, (row, word) in enumerate(zip(bounds, words)):
        assert row["symbol"] == f"boundary{i}"
        expected = "preserved_register_modified" if (word & 31) in (8, 15) else None
        assert row.get("refused") == expected, row
    for big in (False,True):
        if big:
            if not shutil.which("qemu-aarch64_be") and not os.environ.get("ABCD_ARM64_EVIDENCE"):
                continue
            cli.assemble("mixed",program,big=True)
            off = cli.export("mixed.o","mixed-be-off",3,profile="arm64+fp16+frintts+jscvt")
            other = cli.export("mixed.o","mixed-be",profile="arm64+fprcvt")
            for row,alt,disabled in zip(rows,other,off,strict=True):
                assert row["symbol"]==alt["symbol"]==disabled["symbol"]
                assert disabled.get("refused")=="requires_fprcvt"
                assert ((cli.root/"mixed-output"/row["source"]).read_bytes()==
                        (cli.root/"mixed-be"/alt["source"]).read_bytes())
            rows = other
        native = cli.supports_instruction("FPRCVT",big,
            f".inst {cases[0][0]:#x}\nmov x0,#0\nmov x8,#93\nsvc #0",0)
        if native:
            version = execute_original(cases,vectors,big)
            cli.record_differential("mixed.o",rows,off,len(vectors),oracle="qemu",
                                    evidence_name="mixed_guest",runtime=(version,{"max":len(rows)},
                                    dict(observed=["v31","nzcv","fpcr","fpsr"])))
            print("FPRCVT guest:",version,len(rows)*len(vectors),"snapshots")
        cli.record_differential("mixed.o",rows,off,2*len(vectors),oracle="qemu_sequence",
                                native_available=native)
    print("Mixed scalar reference sequences:", len(cases), "functions,",
          len(cases)*2*len(vectors), "host executions")
