# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Independent real-value oracle and generated code checks for FEAT_FP8."""
import bisect
import math
from pathlib import Path
import random
import struct
import subprocess

import elf_cli as cli


def forms():
    for q in range(2):
        for kind in range(4):
            name = ("bf" if kind >= 2 else "f")+str(1+kind%2)+"cvtl"+("2" if q else "")
            for d in (0,1):
                yield (0x2e217820 | kind<<22 | q<<30 | d,
                       f"{name} v{d}.8h,v1.{8<<q}b","wide",kind,q,d)
        for d in (0,1,2):
            yield (0x0e42f420 | q<<30 | d,
                   f"fcvtn v{d}.{8<<q}b,v1.{4<<q}h,v2.{4<<q}h","narrow",16,q,d)
            yield (0x0e02f420 | q<<30 | d,
                   f"fcvtn{'2' if q else ''} v{d}.{8<<q}b,v1.4s,v2.4s","narrow",32,q,d)
            for bits,base,suffix in ((16,0x2ec23c20,"h"),(32,0x2ea2fc20,"s"),(64,0x2ee2fc20,"d")):
                if bits==64 and not q:
                    continue
                shape = str((64<<q)//bits)+suffix
                yield base | q<<30 | d,f"fscale v{d}.{shape},v1.{shape},v2.{shape}","scale",bits,q,d


# Ordered positive values, plus the next bin for overflow rounding.
def positive(code,fmt):
    unit,bias = ((4,15),(8,7))[fmt]
    exp,m = divmod(code,unit)
    return math.ldexp(m/unit+int(exp>0),max(exp,1)-bias)


TABLES = [[positive(i,fmt) for i in range(limit+1)] for fmt,limit in enumerate((124,127))]
IEEE = {16:"<e",32:"<f",64:"<d"}


def wide(byte,fmt,bfloat,down):
    magnitude,sign = byte%128,(byte>>7)<<15
    if fmt>1 or magnitude > (124,126)[fmt]:
        invalid = fmt>1 or fmt==1 or magnitude==125
        return (0x7fc0 if bfloat else 0x7e00),int(invalid)
    if not fmt and magnitude==124:
        return sign | (0x7f80 if bfloat else 0x7c00),0
    x = math.ldexp(TABLES[fmt][magnitude],-(down if bfloat else down%16))
    if bfloat:
        return sign | int.from_bytes(struct.pack("<f",x)[2:],"little"),0
    rounded = struct.pack("<e",x)
    return sign | int.from_bytes(rounded,"little"),24 if struct.unpack("<e",rounded)[0]!=x else 0


def narrow(data,fmt,scale,saturate):
    raw = int.from_bytes(data,"little")
    sign = data[-1]&128
    x = abs(struct.unpack(IEEE[len(data)*8],data)[0])
    if fmt>1:
        return 255,1
    values = TABLES[fmt]
    limit = len(values)-1
    if math.isnan(x):
        return (126,127)[fmt],int(not raw & (512 if len(data)==2 else 1<<22))
    if math.isinf(x):
        return sign | (limit-saturate),0
    x = math.ldexp(x,((scale+16)%32-16) if len(data)==2 else scale)
    j = bisect.bisect_left(values,x)
    if 0<j<=limit:
        low,high = x-values[j-1],values[j]-x
        if low<high or (low==high and j%2):
            j -= 1
    if j>=limit:
        return sign | (limit-saturate),20
    return sign | j,0 if values[j]==x else 24 if x<values[4<<fmt] else 16


def inputs(case):
    _,_,action,size,q,d = case
    rng = random.Random(829)
    for n in range(256):
        a,b = rng.randbytes(16),rng.randbytes(16)
        dst = (bytes(range(16)),a,b)[d]
        fmt = 2 if n>=224 else (n//32)%2
        shift = (0,0,5,15,31,63,8,0)[n//32]
        scale = (0,0,-16,15,-64,63,-1,0)[n//32]
        mode = [fmt,(fmt+1)%2,fmt,shift,2,scale,n%2]
        flags = 0
        if action=="wide":
            a = bytes((8*n+i)%256 for i in range(16))
            if size%2:
                mode[0],mode[1],mode[3],mode[4] = mode[1],mode[0],mode[4],mode[3]
            out = bytearray()
            for x in a[8*q:8*q+8]:
                y,f = wide(x,fmt,size>=2,shift)
                flags |= f
                out.extend(y.to_bytes(2,"little"))
        elif action=="narrow":
            out = bytearray(dst[:8] if size==32 and q else b"")
            for source in (a,b):
                for i in range(0,16 if q or size==32 else 8,size//8):
                    y,f = narrow(source[i:i+size//8],fmt,scale,n%2)
                    flags |= f
                    out.append(y)
        else:
            a,b,out = bytearray(),bytearray(),bytearray()
            for i in range(128//size):
                x = rng.randint(-1024,1024)/32
                amount = rng.randint(-6,6)
                a.extend(struct.pack(IEEE[size],x))
                b.extend(amount.to_bytes(size//8,"little",signed=True))
                if i<(64<<q)//size:
                    out.extend(struct.pack(IEEE[size],math.ldexp(x,amount)))
        yield a+b+struct.pack("<5BbB",*mode),out.ljust(16,b"\0")+struct.pack("<Q",flags|1<<27)


HOST = r"""
#include <array>
#include <cassert>
#include <cstdlib>
#include <cstdio>
#include "abcd/arm64/floating.h"
#include "abcd/native/vector.h"
struct RegisterState {
    std::array<std::array<std::uint64_t,2>,32> vectors{};
    std::uint64_t fpcr=0, fpsr=1u<<27;
    abcd::arm64::Float8Mode mode{};
    unsigned reads=0;
    auto fp8_mode(){ ++reads; return mode; }
    void fp_trap(unsigned bit){ throw bit; }
};
void exhaustive_half() {
    RegisterState s;
    for(unsigned fmt=0;fmt<2;++fmt) {
        s.mode.destination=fmt;
        for(unsigned i=0;i<65536;++i) {
            s.fpsr=0;
            std::putchar(abcd::arm64::NarrowFloat8<16>(s,i,s.mode));
            std::putchar(s.fpsr);
        }
    }
}
void boundaries() {
    using namespace abcd::arm64;
    RegisterState s;
    s.fpsr=0;
    assert(FloatScale<64>(s,0x3ff0000000000000ULL,0x8000000000000000ULL)==0 && s.fpsr==24);
    s.fpsr=0;
    assert(FloatScale<64>(s,0x3ff0000000000000ULL,0x7fffffffffffffffULL)==0x7ff0000000000000ULL);
    assert(s.fpsr==20);
    s.fpsr=0;
    s.fpcr=2|(1u<<24);
    assert(FloatScale<32>(s,1,23)==0x00800000 && s.fpsr==128);
    s.fpcr=1;
    s.fpsr=0;
    assert(FloatScale<32>(s,1,23)==0 && !s.fpsr);
    s.fpcr=0;
    assert(NarrowFloat8<16>(s,0x3c80,s.mode)==0x3c && s.fpsr==16);
    s.mode.destination=1;
    s.mode.saturate=true;
    s.fpsr=0;
    assert(NarrowFloat8<16>(s,0x7bff,s.mode)==0x7e && s.fpsr==20);
}
void late_trap(void (*fn)(RegisterState&),unsigned input,unsigned lane) {
    RegisterState s;
    s.fpcr=1u<<8;
    s.vectors[0]={123,456};
    s.vectors[input][1]=lane==8 ? 0x7d00000000000000ULL :
                        lane==16 ? 0x7c01000000000000ULL : 0x7f80000100000000ULL;
    auto prior=s.vectors;
    try {fn(s); std::abort();} catch(unsigned reason) {assert(reason==1);}
    assert(s.vectors==prior && s.reads==1);
}
void run(void (*fn)(RegisterState&), unsigned d, unsigned reads) {
    for(int i=0;i<256;++i){
        RegisterState s;
        auto* p=reinterpret_cast<unsigned char*>(&s.vectors[0]);
        for(int j=0;j<16;++j)p[j]=j;
        assert(std::fread(&s.vectors[1],16,2,stdin)==2);
        unsigned char m[7];
        assert(std::fread(m,1,7,stdin)==7);
        s.mode={m[0],m[1],m[2],m[3],m[4],std::bit_cast<std::int8_t>(m[5]),bool(m[6])};
        auto prior=s.vectors;
        fn(s);
        prior[d]=s.vectors[d];
        assert(prior==s.vectors && s.reads==reads);
        std::fwrite(&s.vectors[d],16,1,stdout);
        std::fwrite(&s.fpsr,8,1,stdout);
    }
}
"""


def verify(compiler):
    cases = list(forms())
    cli.check_assembler(cases,"armv9.5-a+fp8")
    cli.assemble("fp8","".join(cli.function(f"fp8_{i}",f".inst {word:#x}\nret")
                              for i,(word,*_) in enumerate(cases)))
    off = cli.export("fp8.o","fp8-off",3,profile="arm64+fp16+bf16")
    assert len(off)==len(cases)
    for row,case in zip(off,cases):
        assert row.get("refused")=="requires_fp8",(case,row)
    rows = cli.export("fp8.o","fp8-on",profile="arm64+fp8")
    assert [r["symbol"] for r in rows]==[f"fp8_{i}" for i in range(len(cases))]
    code = HOST+"\n".join((cli.root/"fp8-on"/r["source"]).read_text() for r in rows)
    code += "int main(){\nboundaries();\n"
    data,expected = bytearray(),bytearray()
    for row,case in zip(rows,cases):
        if case[4] and case[2]!="scale":
            source,lane = (1,8) if case[2]=="wide" else (2,case[3])
            code += f"late_trap({row['id']},{source},{lane});\n"
        for source,reference in inputs(case):
            data.extend(source)
            expected.extend(reference)
        code += f"run({row['id']},{case[-1]},{int(case[2]!='scale')});\n"
    (cli.root/"fp8.cc").write_text(code+"exhaustive_half();}\n")
    include = Path(__file__).resolve().parents[2]/"include"
    cli.call("ccache",compiler,"-std=c++20","-O2","-I",str(include),"-c","fp8.cc","-o","fp8_host.o")
    cli.call(compiler,"fp8_host.o","-o","fp8_host")
    actual = subprocess.check_output([cli.root/"fp8_host"],cwd=cli.root,input=data)
    # Exhaustive helper checks are separate from the generated vector probes.
    actual,half = actual[:len(expected)],actual[len(expected):]
    assert len(actual)==len(expected) and len(half)==2*65536*2
    for fmt in (0,1):
        for bits in range(65536):
            pos = 2*(fmt*65536+bits)
            result = narrow(bits.to_bytes(2,"little"),fmt,0,False)
            assert tuple(half[pos:pos+2])==result,(fmt,bits,result,half[pos:pos+2])
    for i in range(0,len(expected),24):
        assert actual[i:i+24]==expected[i:i+24], (cases[i//24//256],i//24%256,
                                                   actual[i:i+24].hex(),expected[i:i+24].hex())
    cli.record_differential("fp8.o",rows,off,256,oracle="numeric_model")
    print("FP8 vector comparisons:",len(actual)//24)
