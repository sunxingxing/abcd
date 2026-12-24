# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""LSFE single-transaction checks against exact integer arithmetic."""
from pathlib import Path
import random
import struct
import subprocess

import elf_cli as cli

# Register spelling, total bits, explicit fraction bits.
FORMATS = (("h", 16, 7), ("h", 16, 10), ("s", 32, 23), ("d", 64, 52))
ACTIONS = ("add", "max", "min", "maxnm", "minnm")


def cases():
    for size, (reg, bits, _) in enumerate(FORMATS):
        for index, name in enumerate(ACTIONS):
            for store in (False, True):
                for mode, suffix in enumerate(("", "l") if store else ("", "l", "a", "al")):
                    mnemonic = ("st" if store else "ld") + ("bf" if size == 0 else "f") + name + suffix
                    for src in (1, 31):
                        dst = 31 if store or src == 31 else 0
                        word = (0x3c200060 | size << 30 | mode << 22 | src << 16 |
                                store << 15 | (0, 4, 5, 6, 7)[index] << 12 | dst)
                        output = "" if store else f"{reg}{dst},"
                        yield word, f"{mnemonic} {reg}{src},{output}[x3]", size, index, mode, src, dst, store


def reference(size, action, a, b, control):
    # Finite numbers are signed multiples of the smallest subnormal.
    # Compute the exact sum before rounding once to the destination format.
    _, bits, frac = FORMATS[size]
    sign = 1 << (bits-1)
    unit = 1 << frac
    inf = sign-unit
    nan = inf + unit//2
    flush = control & ((1 << 19) if size == 1 else (1 << 24) | 1)
    if flush:
        a, b = (x & sign if x % sign < unit else x for x in (a,b))
    if max(a % sign, b % sign) > inf:
        if action >= 3:
            if a % sign >= nan and b % sign <= inf:
                return b
            if b % sign >= nan and a % sign <= inf:
                return a
        return nan
    if action:
        def key(x):
            return ~x if x & sign else x
        return (min if action in (2,4) else max)(a,b,key=key)
    if max(a % sign, b % sign) == inf:
        if a ^ b == sign:
            return nan
        return a if a % sign == inf else b

    def units(x):
        exponent, fraction = divmod(x % sign, unit)
        value = ((unit+fraction) << (exponent-1)) if exponent else fraction
        return -value if x & sign else value
    total = units(a)+units(b)
    mode = (control >> 22) & 3
    if not total:
        return a if a == b else sign if mode == 2 else 0
    polarity = sign if total < 0 else 0
    shift = max(0, abs(total).bit_length()-1-frac)
    whole, remainder = divmod(abs(total), 1 << shift)
    if remainder:
        if mode == 0:
            whole += 2*remainder+(whole & 1) > 1 << shift
        elif mode == (2 if total < 0 else 1):
            whole += 1
    encoded = shift*unit + whole
    if encoded >= inf:
        encoded = inf if mode in (0, 2 if total < 0 else 1) else inf-1
    return polarity | (0 if flush and encoded < unit else encoded)


def samples(size):
    _, bits, frac = FORMATS[size]
    sign = 1 << (bits-1)
    unit = 1 << frac
    inf = sign-unit
    one = (sign//2)-unit
    edge = (0, 1, unit-1, unit, one, one+1, one-(frac+1)*unit, inf-1,
            inf, inf+1, inf+unit//2, sign, sign|one, sign|inf, 2*sign-1)
    rng = random.Random(size)
    for mode in range(4):
        for extra in (0, 1, 1 << 19, 1 << 24):
            # Also enable traps and alternative handling in the outer state.
            control = (mode << 22) | extra | 0x9f02
            for a in edge:
                for b in edge:
                    yield a,b,control
            for _ in range(64):
                yield rng.getrandbits(bits),rng.getrandbits(bits),control


HOST = r"""
#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include "abcd/arm64/floating.h"
using u32=unsigned;
using u64=unsigned long long;
struct RegisterState {
    std::array<std::array<u64,2>,32> vectors{};
    u64 x3=8, fpcr=0, fpsr=123;
    unsigned calls=0;
    bool fault=false;
    u64 input=0;
    std::array<unsigned char,24> memory{};
    template<unsigned Bits, bool Big, class Update>
    u64 update(u64 addr, Update transform, u64 value, bool stack, bool tag) {
        assert(++calls==1 && addr==8 && !stack && tag && input==value);
        if(fault) throw 1;
        u64 old=0;
        for(unsigned i=0;i<Bits/8;++i)
            old|=u64(memory.at(addr+i))<<((Big ? Bits/8-i-1 : i)*8);
        const auto result=transform(old,value);
        for(unsigned i=0;i<Bits/8;++i)
            memory.at(addr+i)=result>>((Big ? Bits/8-i-1 : i)*8);
        return old;
    }
"""

CHECK = r"""
};
void check(void (*fn)(RegisterState&), unsigned bytes, unsigned src, unsigned dst,
           bool store, unsigned count) {
    for(unsigned n=0;n<count;++n) {
        RegisterState s;
        u64 control[2];
        assert(std::fread(control,8,2,stdin)==2);
        s.input=control[0]; s.fpcr=control[1];
        s.vectors[dst]={15,94};
        s.vectors[src]={s.input | (~0ull >> (64-bytes*8) ^ ~0ull),89};
        u64 old;
        assert(std::fread(&old,8,1,stdin)==1);
        s.memory.fill(0xcf);
        auto expected=s.memory;
        assert(std::fread(s.memory.data()+8,1,bytes,stdin)==bytes);
        assert(std::fread(expected.data()+8,1,bytes,stdin)==bytes);
        auto vectors=s.vectors;
        if(!n) {
            auto denied=s;
            denied.fault=true;
            try {fn(denied); std::abort();} catch(int) {}
            assert(denied.calls==1 && denied.memory==s.memory && denied.vectors==vectors);
        }
        if(!store) vectors[dst]={old,0};
        fn(s);
        assert(s.calls==1 && s.memory==expected && s.vectors==vectors);
        assert(s.fpcr==control[1] && s.fpsr==123 && s.x3==8);
    }
}
"""


def verify_destinations():
    # Only V8 through V15 have a callee-saved low half. A discarded old
    # value must preserve an address carried through V31, unlike LDFADD.
    forms = [cli.function(f"destination{i}", f".inst {0xbc210060 | i:#x}\nret")
             for i in (7, 8, 15, 16)]
    for i, word in enumerate((0xbc21807f, 0xbc21007f)):
        forms.append(cli.function(f"alias{i}", f"fmov d31,x3\n.inst {word:#x}\nfmov x2,d31\nldr w0,[x2]\nret"))
    cli.assemble("lsfe_bounds", "".join(forms))
    rows = cli.export("lsfe_bounds.o", "lsfe-bounds", 3, profile="arm64+lsfe")
    saved = "preserved_register_modified"
    assert [r.get("refused") for r in rows] == [None, saved, saved, None, None, None]
    for row, base in zip(rows[-2:], ("address3", "s.x2")):
        text = (cli.root/"lsfe-bounds"/row["source"]).read_text()
        assert f"s.load_le<32>({base}," in text, text


def verify(compiler):
    verify_destinations()
    forms = list(cases())
    assert len({x[0] for x in forms}) == len(forms) == 240
    cli.check_assembler(forms, "armv9.6-a+lsfe")
    (cli.root/"lsfe.S").write_text("".join(cli.function(f"fpupdate{i}", f".inst {word:#x}\nret")
                                          for i,(word,*_) in enumerate(forms)))
    for order, endian in (("le","little"), ("be","big")):
        cli.call("ccache", "aarch64-linux-gnu-gcc", "-m"+endian+"-endian",
                 "-c", "lsfe.S", "-o", "lsfe.o")
        off = cli.export("lsfe.o", "lsfe-off-"+order, 3, profile="arm64+lse128+lsui+fp16")
        assert len(off)==len(forms) and all(r.get("refused")=="requires_lsfe" for r in off)
        rows = cli.export("lsfe.o", "lsfe-on-"+order, profile="arm64+lsfe")
        assert [r["symbol"] for r in rows] == [f"fpupdate{i}" for i in range(len(forms))]
        code = HOST
        methods = [f"atomic{suffix}_{order}" for suffix in ("","_release","_acquire","_acquire_release")]
        for method in methods:
            code += (f"template<unsigned Bits,class... Args> u64 {method}(Args... args) {{"
                     f"return update<Bits,{str(order=='be').lower()}>(args...);}}\n")
        code += CHECK
        checks = []
        records = {}
        with (cli.root/"updates.bin").open("wb") as output:
            for row, (_,asm,size,action,mode,src,dst,store) in zip(rows,forms):
                bits = FORMATS[size][1]
                width = bits//8
                text = (cli.root/("lsfe-on-"+order)/row["source"]).read_text()
                assert text.count(f"s.{methods[mode]}<{bits}>(")==1, (asm,text)
                code += "\n"+text
                if (size,action) not in records:
                    data = bytearray()
                    for a,b,control in samples(size):
                        data += struct.pack("=QQQ",b,control,a)
                        data += a.to_bytes(width,endian)
                        data += reference(size,action,a,b,control).to_bytes(width,endian)
                    records[size,action] = data
                data = records[size,action]
                output.write(data)
                count = len(data)//(24+2*width)
                checks.append(f"check({row['id']},{width},{src},{dst},{int(store)},{count});")
        code += "\nint main(){\n"+"\n".join(checks)+"\nassert(std::getchar()==EOF);\n}\n"
        (cli.root/"updates.cc").write_text(code)
        cli.call("ccache",compiler,"-std=c++20","-O2","-I",str(Path(__file__).resolve().parents[2]/"include"),
                 "-c","updates.cc","-o","updates.o")
        cli.call(compiler,"updates.o","-o","updates")
        with (cli.root/"updates.bin").open("rb") as inputs:
            subprocess.run([cli.root/"updates"],cwd=cli.root,stdin=inputs,check=True)
        cli.record_differential("lsfe.o", rows, off, count+1, oracle="callback")
        print("LSFE host",order,len(forms)*count,"updates and",len(forms),"faults")
