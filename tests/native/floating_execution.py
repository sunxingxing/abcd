# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Compare recovered scalar FP effects with our freestanding ARM64 guest."""
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

import elf_cli as cli


def compare():
    forms = []
    for reg in ("s", "d", "h"):
        if reg == "h":
            first_half = len(forms)
        left, right = reg + "0", reg + "1"
        forms.extend([f"fabs {left},{right}", f"fneg {left},{left}",
                      f"fcmp {left},{right}\nb.vs 1f\nfneg {left},{right}\n1: nop"])
        for opcode in ("fmin", "fmax", "fminnm", "fmaxnm"):
            forms.append(f"{opcode} {left},{left},{right}")
        for suffix in ("", "e"):
            forms.extend([f"fcmp{suffix} {left},{right}", f"fcmp{suffix} {left},#0.0"])
        for i, cond in enumerate("eq ne cs cc mi pl vs vc hi ls ge lt gt le al nv".split()):
            forms.append(f"fcsel {left},{left},{right},{cond}")
            for suffix in ("", "e"):
                forms.append(f"fccmp{suffix} {left},{right},#{15-i},{cond}\n"
                             f"fcsel {left},{right},{left},vs")
    guarded = len(forms)
    forms.extend(["fccmpe d0,d1,#9,eq", "fcmp d0,d1\nb.lt 1f\nfabs d0,d1\n1: nop",
                  "fcmp s0,s1\nfcsel s0,s1,s0,gt"])
    vectors = []
    for bits, frac in ((16, 10), (32, 23), (64, 52)):
        sign = 1 << (bits-1)
        inf = sign - (1 << frac)
        one = (sign >> 1) - (1 << frac)
        values = (0, sign, 1, sign+1, (1 << frac)-1, 1 << frac,
                  one, sign+one, inf-1, inf, sign+inf, inf+1,
                  inf+(1 << (frac-1))+7, sign+inf+1)
        for i, a in enumerate(values):
            for j, b in enumerate(values):
                for control in (0, 1 << 19, 1 << 24, 1 << 25):
                    vectors.append((a, b, ((i+j*3) % 16) << 28, control))
    # Force every condition through both flag outcomes with a signaling NaN.
    for flags in range(16):
        vectors.append((0x7ff000007f807c01, 0, flags << 28, 0))
    (cli.root / "vectors").write_bytes(b"".join(struct.pack("<4Q", *v) for v in vectors))
    cli.assemble("floating", "".join(cli.function(f"fp{i}", body+"\nret")
                                     for i, body in enumerate(forms)), "armv8.2-a+fp16")
    baseline = cli.export("floating.o", "baseline", 3)
    assert len(baseline) == len(forms)
    for i, entry in enumerate(baseline):
        reason = "requires_fp16" if first_half <= i < guarded else None
        assert entry.get("refused") == reason, (forms[i], entry)
    rows = cli.export("floating.o", "sources", profile="arm64+fp16")
    assert [r["symbol"] for r in rows] == [f"fp{i}" for i in range(len(forms))]
    # The two lanes, NZCV and sticky FPSR are raw bytes, never host floats.
    setup = [".text", ".global _start", "_start:", "adr x20,results", "mov x23,#0x10"]
    for i in range(len(forms)):
        setup.extend(["adr x21,inputs", f"mov x22,#{len(vectors)}", "1:",
                      "ldp d0,d1,[x21],#16", "fmov v0.d[1],x23", "ldp x2,x3,[x21],#16",
                      "msr nzcv,x2", "msr fpcr,x3", "msr fpsr,x23", f"bl fp{i}",
                      "mrs x2,nzcv", "mrs x3,fpsr", "str q0,[x20],#16",
                      "stp x2,x3,[x20],#16", "subs x22,x22,#1", "b.ne 1b"])
    size = len(forms)*len(vectors)*32
    setup.extend(["mov x0,#1", "adr x1,results", f"ldr x2,={size}", "mov x8,#64",
                  "svc #0", "mov x0,#0", "mov x8,#93", "svc #0", ".ltorg", ".balign 8",
                  "inputs:", '.incbin "vectors"', ".bss", ".balign 16", "results:", f".skip {size}"])
    cli.assemble("oracle", "\n".join(setup)+"\n")
    cli.call("aarch64-linux-gnu-ld", "-static", "-o", "oracle", "oracle.o", "floating.o")
    expected = subprocess.check_output(["qemu-aarch64", "-cpu", "max", "oracle"], cwd=cli.root)
    assert len(expected) == size
    cpp = """
#include <array>
#include <cstdio>
#include <cstdlib>
#include "abcd/arm64/floating.h"
using u32=unsigned;
using u64=unsigned long long;
struct RegisterState {
    std::array<std::array<u64,2>,32> vectors{};
    u64 fpcr=0,fpsr=16;
    bool n=false,z=false,c=false,v=false;
    void fp_trap(unsigned mask) { throw mask; }
};
void set_nzcv(RegisterState& s, unsigned f) {s.n=f&8; s.z=f&4; s.c=f&2; s.v=f&1;}
"""
    cpp += "\n".join((cli.root/"sources"/r["source"]).read_text() for r in rows)
    cpp += "\nvoid (*run[])(RegisterState&)={" + ",".join(r["id"] for r in rows) + "};\n"
    cpp += f"constexpr unsigned guarded = {guarded};\n"
    cpp += """
int main() {
    RegisterState skip;
    skip.fpcr=1<<8;
    skip.vectors[0][0]=0x7ff0000000000001ull;
    run[guarded](skip);
    if(!skip.n || skip.z || skip.c || !skip.v || skip.fpsr!=16) return 3;
    skip.z=true;
    try {run[guarded](skip); return 4;}
    catch(unsigned reason) {if(reason!=1 || !skip.z || skip.fpsr!=16) return 5;}
    RegisterState flush;
    flush.fpcr=(1<<24)|(1<<15);
    try {abcd::arm64::CompareFloat<64>(flush,1,0,false); return 6;}
    catch(unsigned reason) {if(reason!=128 || flush.z || flush.fpsr!=16) return 7;}
    RegisterState trap;
    trap.fpcr=1<<8; trap.z=true;
    try { abcd::arm64::CompareFloat<32>(trap,0x7f800001,0,false); return 1; }
    catch(unsigned reason) { if(reason!=1 || !trap.z || trap.v || trap.fpsr!=16) return 2; }
    for(auto fn:run) {
        std::rewind(stdin);
        u64 x[4];
        while(std::fread(x,8,4,stdin)==4) {
            RegisterState s;
            s.vectors[0]={x[0],16}; s.vectors[1]={x[1],0};
            set_nzcv(s,x[2]>>28); s.fpcr=x[3];
            fn(s);
            u64 flags=(s.n<<3)|(s.z<<2)|(s.c<<1)|s.v;
            u64 out[]{s.vectors[0][0],s.vectors[0][1],flags<<28,s.fpsr};
            std::fwrite(out,8,4,stdout);
        }
    }
}
"""
    (cli.root/"host.cc").write_text(cpp)
    include = Path(__file__).resolve().parents[2] / "include"
    cli.call("ccache", sys.argv[2], "-std=c++20", "-O2", "-I", str(include),
             "-c", "host.cc", "-o", "host.o")
    cli.call(sys.argv[2], "host.o", "-o", "host")
    with (cli.root/"vectors").open("rb") as data:
        actual = subprocess.check_output([cli.root/"host"], stdin=data, cwd=cli.root)
    assert len(actual) == size
    if actual != expected:
        pos = next(i for i in range(size) if expected[i] != actual[i]) // 32
        form, vector = divmod(pos, len(vectors))
        raise AssertionError((forms[form], vectors[vector], struct.unpack_from("<4Q", expected, pos*32),
                              struct.unpack_from("<4Q", actual, pos*32)))
    boundaries = {
        "zero_with_register": (".inst 0x1e212008", "reserved_float_compare"),
        "reserved_type": (".inst 0x1ea02000", "unknown_encoding"),
        "unsaved_select": ("fcsel d8,d0,d1,ne", "preserved_register_modified"),
        "unsaved_abs": ("fabs s15,s0", "preserved_register_modified"),
        "unsaved_neg": ("fneg d9,d31", "preserved_register_modified"),
        "preserved": ("str d8,[sp,#-16]!\nfcsel s8,s31,s0,ge\nldr d8,[sp],#16", None),
        "no_destination": ("fccmpe d8,d15,#15,eq", None),
    }
    cli.assemble("boundary", "".join(cli.function(name, body+"\nret")
                                     for name, (body, _) in boundaries.items()))
    results = cli.export("boundary.o", "bounds", 3)
    assert len(results) == len(boundaries)
    for row in results:
        assert row.get("refused") == boundaries[row["symbol"]][1], row
    print("Scalar FP differential:", len(forms), "functions,", size//32, "executions")


if __name__ == "__main__":
    cli.cli = Path(sys.argv[1]).resolve()
    for tool in ("ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld", "qemu-aarch64"):
        if not shutil.which(tool):
            print("missing", tool)
            sys.exit(77)
    with tempfile.TemporaryDirectory() as work:
        cli.root = Path(work)
        compare()
