# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Compare recovered scalar FP effects with our freestanding ARM64 guest."""
from pathlib import Path
import random
import shutil
import struct
import subprocess
import sys
import tempfile

import elf_cli as cli
import mixed_conversions


def compare(all_scales=False):
    forms = []
    conversions = {}

    def conversion(text, *, to_integer):
        # X0 and D0 are tied to the same observed 64 bits by a bitwise move.
        # Mark only these generated pairs, never arbitrary two-op sequences.
        conversions[f"fp{len(forms)}"] = to_integer
        forms.append(text+"\nfmov d0,x0" if to_integer else "fmov x0,d0\n"+text)

    for reg in ("s", "d", "h"):
        if reg == "h":
            first_half = len(forms)
        left, right = reg + "0", reg + "1"
        forms.extend([f"fabs {left},{right}", f"fneg {left},{left}",
                      f"fcmp {left},{right}\nb.vs 1f\nfneg {left},{right}\n1: nop"])
        forms.append(f"fsqrt {left},{left}")
        for integer, width in (("w0",32), ("x0",64)):
            scales = range(1,width+1) if all_scales else (1,width//2,width)
            for kind in "su":
                for rounding in "npmza":
                    conversion(f"fcvt{rounding}{kind} {integer},{left}", to_integer=True)
                for scale in scales:
                    conversion(f"fcvtz{kind} {integer},{left},#{scale}", to_integer=True)
                for scale in (0,*scales):
                    suffix = f",#{scale}" if scale else ""
                    conversion(f"{kind}cvtf {left},{integer}{suffix}", to_integer=False)
        forms.extend([f"fcvtzs xzr,{left}", f"fcvtzu wzr,{left},#32",
                      f"scvtf {left},xzr", f"ucvtf {left},wzr,#1"])
        for suffix in "npmzaxi":
            forms.append(f"frint{suffix} {left},{left}")
        for opcode in ("fmadd", "fmsub", "fnmadd", "fnmsub"):
            forms.append(f"{opcode} {left},{left},{right},{reg}2")
            forms.append(f"{opcode} {left},{right},{reg}2,{left}")
        for opcode in ("fmin", "fmax", "fminnm", "fmaxnm", "fadd", "fsub", "fmul", "fdiv", "fnmul"):
            forms.append(f"{opcode} {left},{left},{right}")
        for suffix in ("", "e"):
            forms.extend([f"fcmp{suffix} {left},{right}", f"fcmp{suffix} {left},#0.0"])
        forms.append(f"fcsel {left},{right},{right},gt")
        # Isolate the conditional comparison. NZCV and FPSR are observed
        # directly, without relying on a later select to expose the result.
        for suffix in ("", "e"):
            forms.append(f"fccmp{suffix} {left},{right},#5,eq")
        for i, cond in enumerate("eq ne cs cc mi pl vs vc hi ls ge lt gt le al nv".split()):
            forms.append(f"fcsel {left},{left},{right},{cond}")
            for suffix in ("", "e"):
                forms.append(f"fccmp{suffix} {left},{right},#{15-i},{cond}\n"
                             f"fcsel {left},{right},{left},vs")
    guarded = len(forms)
    forms.extend(["fccmpe d0,d1,#9,eq", "fcmp d0,d1\nb.lt 1f\nfabs d0,d1\n1: nop",
                  "fcmp s0,s1\nfcsel s0,s1,s0,gt"])
    forms.extend(f"fcvt {dest}0,{src}0" for dest in "hsd" for src in "hsd" if dest != src)
    limited = len(forms)
    forms.extend(f"frint{width}{suffix} {reg}0,{reg}0"
                 for reg in "sd" for width in (32,64) for suffix in "zx")
    modulo = len(forms)
    conversion("fjcvtzs w0,d0", to_integer=True)
    forms.extend(["fjcvtzs wzr,d0",
                  "fjcvtzs w0,d0\nfcsel d0,d1,d2,eq"])
    vectors = []
    triples = []
    rng = random.Random(0xabc64)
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
        # Halfway cases, cancellation, gradual underflow, directed overflow.
        half_ulp = one - ((frac+1) << frac)
        for mode in range(4):
            for a, b in ((one, half_ulp), (one+1, half_ulp), (sign+one, sign+half_ulp),
                         (one+1, one), (inf-1, one+(1<<frac)), (1<<frac, one-1),
                         ((1<<frac)+1, one+1), (sign+1, one+(1<<frac)), (one, 0)):
                vectors.append((a, b, 0, mode << 22))
            for polarity in (0, sign):
                half = one-(1<<frac)
                for x in (half-1,half,half+1,one+(1<<(frac-1)),one+(1<<frac)+(1<<(frac-2)),
                          one+(frac<<frac)-1, one+(frac<<frac)):
                    vectors.append((polarity+x,0,0,mode<<22))
                for x in (0,1,inf,inf+1,inf+(1<<(frac-1)),inf-1,one+(16<<frac) if bits>16 else one):
                    vectors.append((polarity+x,0,0,(mode<<22)|(1<<26)))
            if bits >= 32:
                for width in (32,64):
                    bound = one + ((width-1)<<frac)
                    for delta in (-1,0,1):
                        for polarity in (0,sign):
                            vectors.append((polarity+bound+delta,0,0,mode<<22))
                if bits == 64:
                    # Rounding can move a valid value outside the signed range.
                    for x in (2147483647.5, -2147483648.5, -2147483648.75):
                        vectors.append((struct.unpack("<Q",struct.pack("<d",x))[0],0,0,mode<<22))
            # (1+ulp)*(1-ulp)-1 retains a nonzero residual only when fused.
            for a,b,c in ((one+1,one-2,sign+one), (one+1,one-2,one),
                          (inf-1,one+(1<<frac),sign+inf-1), (one,one,sign+one),
                          (0,inf,inf+1), (inf,0,inf+(1<<(frac-1))),
                          (inf+1,inf+2,inf+3), (inf,one,sign+inf)):
                triples.append((a,b,0,mode<<22,c))
            # Cancel all leading product bits, including products above 2.
            for _ in range(32):
                a, b = rng.getrandbits(frac), rng.getrandbits(frac)
                product = ((1<<frac)+a)*((1<<frac)+b)
                carry = product.bit_length()-1-2*frac
                addend = one + (carry<<frac) + (product>>(frac+carry)) - (1<<frac)
                triples.append((one+a, one+b, 0, mode<<22, sign+addend))
            for _ in range(256):
                control = (mode << 22) | rng.choice((0, 1<<19, 1<<24, 1<<25))
                vectors.append((rng.getrandbits(bits), rng.getrandbits(bits), 0, control))
    integer_start = len(vectors)
    for width in (32,64):
        for mode in range(4):
            for x in (1, (1<<width)-1, 1<<(width-1), (1<<(width-1))-1, (1<<(width-1))+1):
                vectors.append((x,0,0,mode<<22))
    # FJCVTZS truncates before range checking and wraps even on invalid.
    for number in (2**31-0.5, -2**31-0.5, 2**31+0.5, 2**32+5, -2**32-1,
                   2**52+3, 2**63+2048, 2**83+2**31, 2**84+2**32):
        raw, = struct.unpack("<Q", struct.pack("<d", number))
        vectors.append((raw,0,15 << 28,0))
    integer_end = len(vectors)
    # Force every condition through both flag outcomes with a signaling NaN.
    for flags in range(16):
        vectors.append((0x7ff000007f807c01, 0, flags << 28, 0))
    vectors = [(*v, rng.getrandbits(64)) for v in vectors] + triples
    if all_scales:
        # Exercise every encoding on the same deterministic subset, including
        # all directed rounding modes and integer sign boundaries.
        vectors = vectors[::16] + vectors[integer_start:integer_end]
    (cli.root / "vectors").write_bytes(b"".join(struct.pack("<5Q", *v) for v in vectors))
    cli.assemble("floating", "".join(cli.function(f"fp{i}", body+"\nret")
                                     for i, body in enumerate(forms)), "armv8.5-a+fp16")
    baseline = cli.export("floating.o", "baseline", 3)
    assert len(baseline) == len(forms)
    for i, entry in enumerate(baseline):
        reason = ("requires_fp16" if first_half <= i < guarded else
                  "requires_jscvt" if i >= modulo else
                  "requires_frintts" if i >= limited else None)
        assert entry.get("refused") == reason, (forms[i], entry)
    rows = cli.export("floating.o", "sources", profile="arm64+fp16+frintts+jscvt")
    assert [r["symbol"] for r in rows] == [f"fp{i}" for i in range(len(forms))]
    for body, row in zip(forms, rows):
        if body.startswith(("fcsel ", "fccmp")):
            source = (cli.root/"sources"/row["source"]).read_text()
            assert "if (true)" not in source and "(true) ?" not in source, body
            if body.startswith("fcsel "):
                _, left, right, cond = body.split(",")
                assert (" ? " in source) == (left != right and cond not in ("al", "nv")), body
    # The two lanes, NZCV and sticky FPSR are raw bytes, never host floats.
    setup = [".text", ".global _start", "_start:", "adr x20,results", "mov x23,#0x10", "mov x24,#0x8000000"]
    for i in range(len(forms)):
        setup.extend(["adr x21,inputs", f"mov x22,#{len(vectors)}", "1:",
                      "ldp d0,d1,[x21],#16", "fmov v0.d[1],x23", "ldp x2,x3,[x21],#16",
                      "ldr d2,[x21],#8", "msr nzcv,x2", "msr fpcr,x3", "msr fpsr,x24", f"bl fp{i}",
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
    u64 x0=0,fpcr=0,fpsr=16;
    bool n=false,z=false,c=false,v=false;
    void fp_trap(unsigned mask) { throw mask; }
};
void set_nzcv(RegisterState& s, unsigned f) {s.n=f&8; s.z=f&4; s.c=f&2; s.v=f&1;}
"""
    cpp += "\n".join((cli.root/"sources"/r["source"]).read_text() for r in rows)
    cpp += "\nvoid (*run[])(RegisterState&)={" + ",".join(r["id"] for r in rows) + "};\n"
    cpp += f"constexpr unsigned guarded = {guarded}, modulo = {modulo};\n"
    cpp += """
int main() {
    for (unsigned reason : {1u, 16u, 128u}) {
        RegisterState before;
        before.fpcr=(reason<<8)|(reason==128 ? 1<<24 : 0);
        before.n=before.c=before.v=true;
        before.x0=17;
        before.vectors[0][0]=reason==1 ? 0x7ff0000000000000ull :
                            reason==16 ? 0x3ff8000000000000ull : 1;
        try {run[modulo](before); return 21;}
        catch(unsigned actual) {
            if(actual!=reason || before.x0!=17 || !before.n || !before.c ||
               !before.v || before.z || before.fpsr!=16) return 22;
        }
    }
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
    RegisterState divide;
    divide.fpcr=1u<<9;
    try {abcd::arm64::FloatDivide<32>(divide,0x3f800000,0); return 8;}
    catch(unsigned reason) {if(reason!=2 || divide.fpsr!=16) return 9;}
    RegisterState arithmetic;
    arithmetic.fpcr=(4u|8u|16u)<<8;
    arithmetic.fpsr=0;
    try {abcd::arm64::FloatMultiply<32>(arithmetic,0x7f7fffff,0x40000000); return 10;}
    catch(unsigned reason) {if(reason!=4 || arithmetic.fpsr) return 11;}
    try {abcd::arm64::FloatDivide<32>(arithmetic,1,0x40000000); return 12;}
    catch(unsigned reason) {if(reason!=8 || arithmetic.fpsr) return 13;}
    try {abcd::arm64::FloatSquareRoot<32>(arithmetic,0x40000000); return 14;}
    catch(unsigned reason) {if(reason!=16 || arithmetic.fpsr) return 15;}
    RegisterState limit;
    limit.fpcr=(1u|16u)<<8;
    limit.fpsr=0;
    // 2147483647.5 rounds out of range. Invalid takes priority over inexact.
    try {abcd::arm64::FloatRound<64,32>(limit,0x41dfffffffe00000ull,0,true); return 16;}
    catch(unsigned reason) {if(reason!=1 || limit.fpsr) return 17;}
    try {abcd::arm64::FloatRound<32,0>(limit,0x3fc00000,0,true); return 18;}
    catch(unsigned reason) {if(reason!=16 || limit.fpsr) return 19;}
    try {abcd::arm64::FloatToInteger<32,32,true>(limit,0xbf000000,0,3); return 20;}
    catch(unsigned reason) {if(reason!=16 || limit.fpsr) return 21;}
    try {abcd::arm64::FloatToInteger<32,32,true>(limit,0xbf000000,0,4); return 22;}
    catch(unsigned reason) {if(reason!=1 || limit.fpsr) return 23;}
    for(auto fn:run) {
        std::rewind(stdin);
        u64 x[5];
        while(std::fread(x,8,5,stdin)==5) {
            RegisterState s;
            s.vectors[0]={x[0],16}; s.vectors[1]={x[1],0}; s.vectors[2]={x[4],0};
            set_nzcv(s,x[2]>>28); s.fpcr=x[3]; s.fpsr=1u<<27;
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
    mixed_conversions.compare(sys.argv[2], forms, vectors, expected)
    boundaries = {
        "unsaved_modulo": (".inst 0x1e7e0013", "preserved_register_modified"),
        "discard_modulo": (".inst 0x1e7e001f", None),
        "zero_with_register": (".inst 0x1e212008", "reserved_float_compare"),
        "reserved_limited_half": (".inst 0x1ee84000", "unknown_encoding"),
        "bad_fixed_input": (".inst 0x1e027c00", "reserved_fixed_scale"),
        "bad_fixed_output": (".inst 0x1e187c00", "reserved_fixed_scale"),
        "unsaved_integer": ("fcvtzs x19,d0", "preserved_register_modified"),
        "unsaved_from_integer": ("scvtf d8,x0", "preserved_register_modified"),
        "reserved_round": (".inst 0x1e26c000", "unknown_encoding"),
        "reserved_conversion": (".inst 0x1e234000", "unknown_encoding"),
        "same_precision": (".inst 0x1e224000", "unknown_encoding"),
        "unsaved_conversion": ("fcvt h8,d1", "preserved_register_modified"),
        "unsaved_round": ("frintn s15,s1", "preserved_register_modified"),
        "reserved_type": (".inst 0x1ea02000", "unknown_encoding"),
        "unsaved_select": ("fcsel d8,d0,d1,ne", "preserved_register_modified"),
        "unsaved_fused": ("fnmsub s8,s31,s2,s0", "preserved_register_modified"),
        "fused_addend_only": ("fmadd d31,d1,d2,d8", None),
        "unsaved_abs": ("fabs s15,s0", "preserved_register_modified"),
        "unsaved_neg": ("fneg d9,d31", "preserved_register_modified"),
        "preserved": ("str d8,[sp,#-16]!\nfcsel s8,s31,s0,ge\nldr d8,[sp],#16", None),
        "no_destination": ("fccmpe d8,d15,#15,eq", None),
    }
    cli.assemble("boundary", "".join(cli.function(name, body+"\nret")
                                     for name, (body, _) in boundaries.items()))
    results = cli.export("boundary.o", "bounds", 3, profile="arm64+jscvt")
    assert len(results) == len(boundaries)
    for row in results:
        assert row.get("refused") == boundaries[row["symbol"]][1], row
    cli.record_differential("floating.o", rows, baseline, len(vectors),
                            conversions=conversions)
    print("Scalar FP differential:", len(forms), "functions,", size//32, "executions")


if __name__ == "__main__":
    cli.cli = Path(sys.argv[1]).resolve()
    for tool in ("ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld", "qemu-aarch64"):
        if not shutil.which(tool):
            print("missing", tool)
            sys.exit(77)
    with tempfile.TemporaryDirectory() as work:
        cli.root = Path(work)
        compare("--all-scales" in sys.argv[3:])
