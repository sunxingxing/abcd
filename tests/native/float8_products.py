# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Exact integer reference for FP8 multiply, dot and matrix variants."""
from pathlib import Path
import random
import subprocess

import elf_cli as cli
from float8_execution import TABLES

FEATURES = ("fp8dot2","fp8dot4","fp8fma","f8f16mm","f8f32mm")
SAMPLES = 64


def shapes():
    for bits in (16,32):
        feature = "fp8dot2" if bits==16 else "fp8dot4"
        for q in (0,1):
            prefix = (q<<30) | ((bits==16)<<22)
            yield "fdot",feature,bits,64<<q,0,0x0e00fc00|prefix,0
            yield "fdot",feature,bits,64<<q,0,0x0f000000|prefix,128//bits
        for sel,suffix in enumerate(("b","t") if bits==16 else ("lbb","lbt","ltb","ltt")):
            prefix = (sel<<30) if bits==16 else ((sel>>1)<<30 | (sel&1)<<22)
            for vector,base in enumerate((0x0fc00000,0x0ec0fc00) if bits==16
                                         else (0x2f008000,0x0e00c400)):
                yield "fmlal"+suffix,"fp8fma",bits,128,sel,prefix|base,0 if vector else 16
        yield "fmmla",f"f8f{bits}mm",bits,128,0,0x6e00ec00 | ((bits==32)<<23),0


def forms():
    for name,feature,bits,width,sel,base,lanes in shapes():
        for idx in range(lanes or 1):
            # Every legal index, including the register/index boundary.
            m = 128//lanes-1 if lanes and idx==lanes-1 else 2
            field = ((idx//(lanes//2))<<11 | (idx%(lanes//2))<<(24-lanes.bit_length())
                     if lanes else 0)
            for d in ((0,1,m) if not idx else (0,)):
                group = bits//8 if name=="fdot" else 1
                shape = f"{width//bits}"+("h" if bits==16 else "s")
                right = (f"v{m}.{'b' if group==1 else str(group)+'b'}[{idx}]" if lanes
                         else f"v{m}.{width//8}b")
                asm = f"{name} v{d}.{shape},v1.{width//8}b,{right}"
                yield (base | field | m<<16 | 32 | d,asm,feature,bits,width,sel,
                       idx if lanes else None,d,m)


# Reference represents finite values as unbounded signed dyadics. A
# common binary point covers all FP32 subnormals and all scaled products.
def unpack(value,fmt):
    mag = value & 127
    if fmt>1 or mag>(124,126)[fmt]:
        return None
    if not fmt and mag==124:
        return "inf"
    return TABLES[fmt][mag].as_integer_ratio()


def reference(bits,acc,a,b,fmt1,fmt2,scale,saturate,ah):
    f,bias = (10,15) if bits==16 else (23,127)
    sign = 1<<(bits-1)
    inf = sign-(1<<f)
    nan = inf | (1<<(f-1)) | (sign if ah else 0)
    mag = acc & (sign-1)
    if mag>inf:
        return nan
    infinities = {bool(acc&sign)} if mag==inf else set()
    exp,mant = divmod(mag,1<<f)
    total = ((mant+(1<<f if exp else 0)) << (300+max(1,exp)-bias-f))
    if acc&sign:
        total = -total
    negative_zero = acc==sign
    scale = scale%16 if bits==16 else scale
    for x,y in zip(a,b):
        left,right = unpack(x,fmt1),unpack(y,fmt2)
        if left is None or right is None:
            return nan
        negative = bool((x^y)&128)
        zero = not (x&127) or not (y&127)
        negative_zero &= zero and negative
        if "inf" in (left,right):
            if zero:
                return nan
            infinities.add(negative)
        else:
            prod = ((left[0]*right[0]) << (300-scale))//(left[1]*right[1])
            total += -prod if negative else prod
    if infinities:
        return nan if len(infinities)>1 else inf | (sign if True in infinities else 0)
    if not total:
        return sign if negative_zero else 0
    exponent = max(1-bias,abs(total).bit_length()-301)
    step = 1 << (300+exponent-f)
    units,rem = divmod(abs(total),step)
    units += 2*rem>step or (2*rem==step and units%2)
    packed = ((exponent+bias-1)<<f)+units
    return (sign if total<0 else 0) | (inf-int(saturate) if packed>=inf else packed)


def sample(case,n,rng):
    _,_,feature,bits,width,sel,index,d,m = case
    size = bits//8
    regs = [rng.randbytes(16) for _ in range(3)]
    fmt1,fmt2 = n&1,n>>1&1
    scale = (0,1,15,16,31,63,75,127)[n//8]
    if n in (12,13):
        fmt1,fmt2 = (2,0) if n==12 else (0,7)
    if n<8:
        # Signed zeros, saturated results, invalid products and NaNs.
        pattern = ((128,0),(0,128),(123,123),(126,126),(124,0),(60,60),(1,1),(255,255))[n]
        regs = [(1<<(bits-1)).to_bytes(size,"little")*(16//size),
                bytes([pattern[0]])*16,bytes([pattern[1]])*16]
    if 8<=n<=11:
        fmt1 = fmt2 = scale = 0
        # Large products cancel across the middle of a matrix row.
        # A floating intermediate would lose the tiny remaining term.
        patterns = ((123,1,251,0),(123,123,123,123),(124,252,0,0),(123,251,0,0))
        regs = [int(n==11).to_bytes(size,"little")*(16//size),
                bytes(patterns[n-8])*4,bytes([123,1,123,1])*4]
    acc = regs[0 if d==0 else 1 if d==1 else 2]
    left,right = regs[1:]
    result = bytearray()
    for i in range(width//bits):
        if feature=="fp8fma":
            a = [left[i*size+sel]]
            b = [right[i*size+sel if index is None else index]]
        elif feature.startswith("fp8dot"):
            j = i if index is None else index
            a,b = left[i*size:(i+1)*size],right[j*size:(j+1)*size]
        else:
            tile = i//4*4*size
            r,c = tile+(i//2%2)*2*size,tile+(i%2)*2*size
            a,b = left[r:r+2*size],right[c:c+2*size]
        value = int.from_bytes(acc[i*size:(i+1)*size],"little")
        out = reference(bits,value,a,b,fmt1,fmt2,scale,(n>>2)&1,(n>>3)&1)
        result.extend(out.to_bytes(size,"little"))
    controls = bytes((fmt1,fmt2,scale,(n>>2)&1,(n>>3)&1))
    return b"".join(regs)+controls,result.ljust(16,b"\0")


HOST = r"""
#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include "abcd/arm64/floating.h"
#include "abcd/native/vector.h"
struct RegisterState {
    std::array<std::array<std::uint64_t,2>,32> vectors{};
    std::uint64_t fpcr=0, fpsr=1u<<27;
    abcd::arm64::Float8Mode mode{};
    unsigned reads=0;
    auto fp8_mode(){ ++reads; return mode; }
    void fp_trap(unsigned){ std::abort(); }
};
template<unsigned Bits> void all_pairs() {
    for(unsigned x=0;x<2;++x) for(unsigned y=0;y<2;++y) {
        abcd::arm64::Float8Mode mode{};
        mode.source1=x;
        mode.source2=y;
        for(unsigned i=0;i<65536;++i) {
            mode.downscale1=i%32;
            mode.saturate_product=i%7==0;
            unsigned sum=Bits==16 ? i : i*65537u;
            unsigned result=abcd::arm64::Float8DotAdd<Bits,1>(0x03c09f00u,mode,i>>8,i&255,sum);
            for(unsigned shift=0;shift<32;shift+=8) std::putchar((result>>shift)&255);
        }
    }
}
void run(void (*fn)(RegisterState&), unsigned d, unsigned m, unsigned samples) {
    while(samples--){
        RegisterState s;
        for(unsigned reg:{0u,1u,m}) assert(std::fread(&s.vectors[reg],16,1,stdin)==1);
        unsigned char x[5];
        assert(std::fread(x,1,5,stdin)==5);
        s.mode={x[0],x[1],0,x[2],13,0,!x[3],bool(x[3])};
        s.fpcr=0x03c09f00u | (x[4]<<1);
        auto prior=s.vectors;
        fn(s);
        prior[d]=s.vectors[d];
        assert(prior==s.vectors && s.reads==1 && s.fpsr==(1u<<27));
        std::fwrite(&s.vectors[d],16,1,stdout);
    }
}
"""


def verify(compiler):
    cases = list(forms())
    cli.check_assembler(cases,"armv9.5-a+"+"+".join(FEATURES))
    cli.assemble("products","".join(cli.function(f"product{i}",f".inst {word:#x}\nret")
                                     for i,(word,*_) in enumerate(cases)))
    off = cli.export("products.o","products-off",3,profile="arm64+fp8+fp16+bf16")
    assert len(off)==len(cases)
    for case,row in zip(cases,off):
        assert row.get("refused")=="requires_"+case[2],(case,row)
    rows = cli.export("products.o","products-on",profile="arm64+"+"+".join(FEATURES))
    assert [r["symbol"] for r in rows]==[f"product{i}" for i in range(len(cases))]
    code = HOST+"\n".join((cli.root/"products-on"/r["source"]).read_text() for r in rows)
    data,expected = bytearray(),bytearray()
    rng = random.Random(1181)
    code += "int main(){\n"
    for row,case in zip(rows,cases):
        code += f"run({row['id']},{case[-2]},{case[-1]},{SAMPLES});\n"
        for n in range(SAMPLES):
            source,result = sample(case,n,rng)
            data.extend(source)
            expected.extend(result)
    (cli.root/"products.cc").write_text(code+"all_pairs<16>(); all_pairs<32>();}\n")
    include = Path(__file__).resolve().parents[2]/"include"
    cli.call("ccache",compiler,"-std=c++20","-O1","-I",str(include),"-c","products.cc","-o","products_host.o")
    cli.call(compiler,"products_host.o","-o","products_host")
    actual = subprocess.check_output([cli.root/"products_host"],cwd=cli.root,input=data)
    # This scalar cross-check does not count as additional instruction executions.
    actual,pairs = actual[:len(expected)],actual[len(expected):]
    assert len(actual)==len(expected) and len(pairs)==8*65536*4
    offset = 0
    for bits in (16,32):
        for fmt1 in (0,1):
            for fmt2 in (0,1):
                for i in range(65536):
                    acc = i if bits==16 else i*65537
                    exact = reference(bits,acc,[i>>8],[i&255],fmt1,fmt2,i%32,i%7==0,False)
                    value = int.from_bytes(pairs[offset:offset+4],"little")
                    assert value==exact,(bits,i,fmt1,fmt2,value,exact)
                    offset += 4
    for i in range(0,len(actual),16):
        assert actual[i:i+16]==expected[i:i+16],(cases[i//16//SAMPLES],i//16%SAMPLES,
                                                 actual[i:i+16].hex(),expected[i:i+16].hex())
    cli.record_differential("products.o",rows,off,SAMPLES,oracle="numeric_model")
    print("FP8 product vector comparisons:",len(actual)//16)
