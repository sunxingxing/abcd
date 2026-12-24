# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Compare mixed scalar register conversions with equivalent guest sequences."""
from pathlib import Path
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


def compare(compiler, forms, vectors, guest):
    cases = list(probes())
    assert len(set(word for word, *_ in cases)) == len(cases) == 96
    cli.assemble("mixed", "".join(cli.function(f"mixed{i}", f".inst {word:#x}\nret")
                                 for i, (word, *_) in enumerate(cases)))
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
    cli.record_differential("mixed.o", rows, off, 2*len(vectors), oracle="qemu_sequence")
    print("Mixed scalar reference sequences:", len(cases), "functions,",
          len(cases)*2*len(vectors), "host executions")
