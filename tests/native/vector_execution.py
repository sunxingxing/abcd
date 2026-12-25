# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Compare packed vector operations with a self-assembled ARM64 guest."""
from pathlib import Path
import random
import shutil
import struct
import subprocess
import sys
import tempfile

import absolute_extrema
import float8_execution
import float8_products
import bfloat_execution
import half_dot
import elf_cli as cli
import packed_lookup
import vector_transform


def integer_misc():
    for shape in ("8b","16b","4h","8h","2s","4s","2d","b","h","s","d"):
        scalar = len(shape) == 1
        width = 8 << "bhsd".index(shape[-1])
        def operand(i):
            return f"{shape}{i}" if scalar else f"v{i}.{shape}"
        ops = ["sqabs","sqneg","suqadd","usqadd"]
        if not scalar:
            ops.extend(f"rev{group}" for group in (16,32,64) if width < group)
            if width == 8:
                ops.extend(("cnt","not","rbit"))
            if width < 64:
                ops.extend(("clz","cls"))
        if not scalar or width == 64:
            ops.extend(("abs","neg","cmgt","cmge","cmeq","cmle","cmlt"))
        for op in ops:
            for source in (0,1):
                zero = ",#0" if op.startswith("cm") else ""
                yield f"{op} {operand(0)},{operand(source)}{zero}"


def scalar_arithmetic():
    for width, reg in zip((8,16,32,64), "bhsd"):
        ops = "sqadd uqadd sqsub uqsub sqshl uqshl sqrshl uqrshl"
        if width == 64:
            ops += " add sub cmgt cmge cmhi cmhs cmeq cmtst sshl ushl srshl urshl"
        for op in ops.split():
            for left,right in ((1,2),(0,2),(1,0),(0,0)):
                yield f"{op} {reg}0,{reg}{left},{reg}{right}"
        for op in ("sqshl","uqshl","sqshlu"):
            for amount in (0,1,width-1):
                yield f"{op} {reg}0,{reg}1,#{amount}"
    for op in "shl sli sshr ushr ssra usra srshr urshr srsra ursra sri".split():
        for amount in ((0,32,63) if op in ("shl","sli") else (1,32,64)):
            yield f"{op} d0,d1,#{amount}"
    for width, dest, source in zip((8,16,32),"bhs","hsd"):
        for n in (0,1):
            for op in ("sqxtn","uqxtn","sqxtun"):
                yield f"{op} {dest}0,{source}{n}"
            for op in "sqshrn uqshrn sqrshrn uqrshrn sqshrun sqrshrun".split():
                for amount in (1,width//2,width):
                    yield f"{op} {dest}0,{source}{n},#{amount}"


def byte_products(mixed):
    aliases = ((1,2),(0,2),(1,0),(0,0))
    for result,source in (("2s","8b"),("4s","16b")):
        for n,m in aliases:
            for op in (("usdot",) if mixed else ("sdot","udot")):
                yield f"{op} v0.{result},v{n}.{source},v{m}.{source}"
            for op in (("sudot","usdot") if mixed else ("sdot","udot")):
                for index in range(4):
                    yield f"{op} v0.{result},v{n}.{source},v{m}.4b[{index}]"
    if mixed:
        for n,m in aliases:
            for op in ("smmla","ummla","usmmla"):
                yield f"{op} v0.4s,v{n}.16b,v{m}.16b"
    else:
        yield "mov v31.16b,v2.16b\nsdot v0.2s,v1.8b,v31.4b[3]"


def indexed_integer():
    for letter, wide, lower, upper, full in (("h","s","4h","8h","4s"),
                                            ("s","d","2s","4s","2d")):
        for index in range(int(upper[:-1])):
            # Alternate live source and destination aliases, even for a
            # selected lane outside the active width of the result.
            operand = f"v{0 if index%2 else 2}.{letter}[{index}]"
            for shape in (lower,upper):
                for op in ("mla","mls","mul","sqdmulh","sqrdmulh"):
                    yield f"{op} v0.{shape},v1.{shape},{operand}"
            for op in ("sqdmulh","sqrdmulh"):
                yield f"{op} {letter}0,{letter}1,{operand}"
            for op in ("sqdmlal","sqdmlsl","sqdmull"):
                yield f"{op} {wide}0,{letter}1,{operand}"
            for suffix,shape in (("",lower),("2",upper)):
                for op in "smull umull smlal umlal smlsl umlsl sqdmull sqdmlal sqdmlsl".split():
                    yield f"{op}{suffix} v0.{full},v1.{shape},{operand}"
    yield "mov v31.16b,v2.16b\nsmlal2 v0.2d,v0.4s,v31.s[3]"
    yield "mov v16.16b,v2.16b\nmul v0.2s,v0.2s,v16.s[2]"


def indexed_float(letter):
    for index in range({"h":8,"s":4,"d":2}[letter]):
        operand = f"v{0 if index%2 else 2}.{letter}[{index}]"
        for op in ("fmul","fmulx","fmla","fmls"):
            yield f"{op} {letter}0,{letter}1,{operand}"
            for shape in {"h":("4h","8h"),"s":("2s","4s"),"d":("2d",)}[letter]:
                yield f"{op} v0.{shape},v1.{shape},{operand}"
    if letter == "d":
        yield "mov v31.16b,v2.16b\nfmla d0,d0,v31.d[1]"


def rounding_products():
    # This exact word used to be mistaken for a reserved USDOT encoding.
    yield ".inst 0x6f82f020"  # sqrdmlsh v0.4s,v1.4s,v2.s[0]
    for op in ("sqrdmlah","sqrdmlsh"):
        for letter,shapes,count in (("h",("4h","8h"),8),("s",("2s","4s"),4)):
            for shape in (letter,*shapes):
                def reg(i):
                    return f"{letter}{i}" if shape==letter else f"v{i}.{shape}"
                for left,right in ((1,2),(0,2),(1,0),(0,0)):
                    yield f"{op} {reg(0)},{reg(left)},{reg(right)}"
                for index in range(count):
                    for right in (0,2):
                        yield f"{op} {reg(0)},{reg(1)},v{right}.{letter}[{index}]"
    yield "mov v31.16b,v2.16b\nsqrdmlah s0,s0,v31.s[3]"


def doubling_products():
    for src,wide,lower,upper,full in (("h","s","4h","8h","4s"),("s","d","2s","4s","2d")):
        for left,right in ((1,2),(0,2),(1,0),(0,0)):
            for op in ("sqdmulh","sqrdmulh"):
                yield f"{op} {src}0,{src}{left},{src}{right}"
                for shape in (lower,upper):
                    yield f"{op} v0.{shape},v{left}.{shape},v{right}.{shape}"
            for op in ("sqdmull","sqdmlal","sqdmlsl"):
                yield f"{op} {wide}0,{src}{left},{src}{right}"
                for suffix,shape in (("",lower),("2",upper)):
                    yield f"{op}{suffix} v0.{full},v{left}.{shape},v{right}.{shape}"


def operations():
    yield from scalar_arithmetic()
    yield from doubling_products()
    for n,m in ((1,2),(0,2),(1,0),(0,0)):
        for suffix,shape in (("","8b"),("2","16b")):
            yield f"pmul v0.{shape},v{n}.{shape},v{m}.{shape}"
            yield f"pmull{suffix} v0.8h,v{n}.{shape},v{m}.{shape}"
    yield from integer_misc()
    for source in (0,1):
        yield f"addp d0,v{source}.2d"
    for shape in ("8b", "16b", "4h", "8h", "2s", "4s", "2d"):
        opcodes = "add sub cmeq cmgt cmge cmhi cmhs cmtst"
        opcodes += " zip1 zip2 uzp1 uzp2 trn1 trn2 addp sqadd uqadd sqsub uqsub"
        if shape != "2d":
            opcodes += " shadd uhadd srhadd urhadd shsub uhsub sabd uabd saba uaba"
            opcodes += " smaxp sminp umaxp uminp"
            opcodes += " mul mla mls smin smax umin umax"
        if shape.endswith("b"):
            opcodes += " and orr eor bic orn bsl bit bif"
        for opcode in opcodes.split():
            for n, m in ((1, 2), (0, 2), (1, 0), (0, 0)):
                yield f"{opcode} v0.{shape},v{n}.{shape},v{m}.{shape}"
        if shape.endswith("b"):
            for offset in range(int(shape[:-1])):
                yield f"ext v0.{shape},v1.{shape},v2.{shape},#{offset}"
                yield f"ext v0.{shape},v0.{shape},v1.{shape},#{offset}"
        if shape not in ("2d", "2s"):
            dest = shape[-1]
            for opcode in ("addv","sminv","smaxv","uminv","umaxv","saddlv","uaddlv"):
                target = {"b":"h","h":"s","s":"d"}[dest] if opcode.endswith("lv") else dest
                for source in (0,1):
                    yield f"{opcode} {target}0,v{source}.{shape}"
    for lower, upper, wide in (("8b","16b","8h"),("4h","8h","4s"),("2s","4s","2d")):
        width = 64//int(lower[:-1])
        for suffix, narrow in (("",lower),("2",upper)):
            for source in (0,1):
                yield f"shll{suffix} v0.{wide},v{source}.{narrow},#{width}"
            for opcode in ("sshll","ushll"):
                for distance in (0,1,width-1):
                    yield f"{opcode}{suffix} v0.{wide},v0.{narrow},#{distance}"
            for opcode in ("shrn","rshrn","sqshrn","uqshrn","sqrshrn","uqrshrn","sqshrun","sqrshrun"):
                for distance in (1,width//2,width):
                    yield f"{opcode}{suffix} v0.{narrow},v1.{wide},#{distance}"
        for opcode in ("xtn","sqxtn","uqxtn","sqxtun"):
            for suffix, target in (("",lower),("2",upper)):
                for source in (0,1):
                    yield f"{opcode}{suffix} v0.{target},v{source}.{wide}"
        for suffix, narrow in (("",lower),("2",upper)):
            for n,m in ((1,2),(0,2),(1,0),(0,0)):
                for opcode in ("addhn","subhn","raddhn","rsubhn"):
                    yield f"{opcode}{suffix} v0.{narrow},v{n}.{wide},v{m}.{wide}"
                for opcode in ("saddw","ssubw","uaddw","usubw"):
                    yield f"{opcode}{suffix} v0.{wide},v{n}.{wide},v{m}.{narrow}"
        for narrow, target in ((lower,str(int(wide[:-1])//2)+wide[-1]),(upper,wide)):
            for opcode in ("saddlp","uaddlp","sadalp","uadalp"):
                for source in (0,1):
                    yield f"{opcode} v0.{target},v{source}.{narrow}"
        for kind in "su":
            for operation in ("addl","subl","mull","mlal","mlsl","abdl","abal"):
                for suffix, source in (("",lower),("2",upper)):
                    for n,m in ((1,2),(0,2),(1,0),(0,0)):
                        yield f"{kind}{operation}{suffix} v0.{wide},v{n}.{source},v{m}.{source}"
    yield "orr v31.16b,v1.16b,v2.16b\nadd v0.2d,v31.2d,v0.2d"


def shifts_and_copies():
    for shape in ("8b","16b","4h","8h","2s","4s","2d"):
        letter = shape[-1]
        width = {"b":8,"h":16,"s":32,"d":64}[letter]
        last = 128//width-1
        reg = "x0" if width==64 else "w0"
        for opcode in ("shl","sli","sshr","ushr","ssra","usra","srshr","urshr","srsra","ursra","sri"):
            left = opcode in ("shl","sli")
            for amount in (0 if left else 1,width//2,width-1 if left else width):
                yield f"{opcode} v0.{shape},v1.{shape},#{amount}"
        for opcode in ("sqshlu","sqshl","uqshl"):
            for distance in (0,1,width-1):
                yield f"{opcode} v0.{shape},v1.{shape},#{distance}"
        for opcode in ("sshl","ushl","srshl","urshl","sqshl","uqshl","sqrshl","uqrshl"):
            for source in (0,2):
                yield f"{opcode} v0.{shape},v1.{shape},v{source}.{shape}"
        yield f"fmov x0,d1\ndup v0.{shape},{reg}"
        for lane in (0,last):
            yield f"dup v0.{shape},v0.{letter}[{lane}]"
        if int(shape[:-1])*width==64:
            continue
        for lane in range(last+1):
            yield f"dup {letter}0,v0.{letter}[{lane}]"
            yield f"ins v0.{letter}[{lane}],v0.{letter}[{last-lane}]"
            yield f"fmov x0,d1\nins v0.{letter}[{lane}],{reg}"
            yield f"umov {reg},v1.{letter}[{lane}]\nfmov d0,x0"
            for dest in ("w0","x0"):
                if width < (32 if dest=="w0" else 64):
                    yield f"smov {dest},v1.{letter}[{lane}]\nfmov d0,x0"


def widening_float_products():
    for n in (2,4):
        for op in ("fmlal","fmlal2","fmlsl","fmlsl2"):
            for left,right in ((1,2),(0,1),(1,0)):
                prefix = f"{op} v0.{n}s,v{left}.{n}h,v{right}."
                yield prefix+f"{n}h"
                for i in range(8):
                    yield prefix+f"h[{i}]"
    yield "ins v15.d[1],v2.d[1]\nfmlsl2 v0.2s,v0.2h,v15.h[7]"
    yield "mov v31.16b,v2.16b\nfmlal2 v0.4s,v0.4h,v31.4h"


def complex_operations():
    for shape in ("4h","8h","2s","4s","2d"):
        for rotation in (0,90,180,270):
            for left,right in ((1,2),(0,1),(1,0)):
                args = f"v0.{shape},v{left}.{shape},v{right}.{shape},#{rotation}"
                yield "fcmla "+args
                if rotation%180:
                    yield "fcadd "+args
            if shape in ("4h","8h","4s"):
                for pair in range(int(shape[0])//2):
                    for source in (0,2):
                        yield f"fcmla v0.{shape},v1.{shape},v{source}.{shape[-1]}[{pair}],#{rotation}"
    yield "mov v31.16b,v2.16b\nfcmla v0.8h,v0.8h,v31.h[3],#270"


def floating_binary_and_masks(shapes):
    for shape in shapes:
        dst, a, b = [f"{shape}{i}" if len(shape) == 1 else f"v{i}.{shape}" for i in range(3)]
        for opcode in ("frecpe","frsqrte") + (("frecpx",) if len(shape)==1 else ()):
            for src in (a,dst):
                yield f"{opcode} {dst},{src}"
        for opcode in ("fcmeq", "fcmge", "fcmgt", "facge", "facgt", "fmulx", "fabd",
                       "frecps", "frsqrts"):
            for left, right in ((a,b), (dst,a), (a,dst)):
                yield f"{opcode} {dst},{left},{right}"
        for opcode in ("fcmeq", "fcmge", "fcmgt", "fcmle", "fcmlt"):
            for left in (a,dst):
                yield f"{opcode} {dst},{left},#0.0"


def floating_conversions(shapes):
    for shape in shapes:
        width = {"h": 16, "s": 32, "d": 64}[shape[-1]]
        registers = [f"{shape}{i}" if len(shape) == 1 else f"v{i}.{shape}" for i in (0, 1)]
        for source in registers:
            operands = f"{registers[0]},{source}"
            for sign in "su":
                yield f"{sign}cvtf {operands}"
                for mode in "npmza":
                    yield f"fcvt{mode}{sign} {operands}"
                for scale in (1, width // 2, width):
                    yield f"{sign}cvtf {operands},#{scale}"
                    yield f"fcvtz{sign} {operands},#{scale}"


def floating_operations(shapes):
    for letter in sorted({shape[-1] for shape in shapes}):
        for opcode in ("faddp","fmaxp","fminp","fmaxnmp","fminnmp"):
            yield f"{opcode} {letter}0,v1.2{letter}"
    for shape in shapes:
        for opcode in "fabs fneg fsqrt frintn frintp frintm frintz frinta frintx frinti".split():
            for source in (0,1):
                yield f"{opcode} v0.{shape},v{source}.{shape}"
        if shape in ("4h","8h","4s"):
            for opcode in ("fminv","fmaxv","fminnmv","fmaxnmv"):
                yield f"{opcode} {shape[-1]}0,v1.{shape}"
        for opcode in "faddp fminp fmaxp fminnmp fmaxnmp fadd fsub fmul fdiv fmin fmax fminnm fmaxnm fmla fmls".split():
            for n,m in ((1,2),(0,2),(1,0),(0,0)):
                yield f"{opcode} v0.{shape},v{n}.{shape},v{m}.{shape}"


def tables_and_constants():
    for shape in ("8b","16b"):
        for length in range(1,5):
            table = ",".join(f"v{(31+i)%32}.16b" for i in range(length))
            for index in (0,2):
                for opcode in ("tbl","tbx"):
                    yield f"mov v31.16b,v1.16b\n{opcode} v0.{shape},{{{table}}},v{index}.{shape}"
        yield f"movi v0.{shape},#171"
    for shape in ("4h","8h","2s","4s"):
        for shift in range(0,16 if shape.endswith("h") else 32,8):
            for op in ("movi","mvni","orr","bic"):
                yield f"{op} v0.{shape},#165,lsl #{shift}"
        if shape.endswith("s"):
            for op in ("movi","mvni"):
                for shift in (8,16):
                    yield f"{op} v0.{shape},#165,msl #{shift}"
    for dest in ("d0","v0.2d"):
        yield f"movi {dest},#0xff0000ffff00ff00"
    for shape in ("2s","4s","2d"):
        for value in ("1.0","-0.125","31.0"):
            yield f"fmov v0.{shape},#{value}"


def estimate_boundaries():
    # Exercise the decompiled bodies separately so exhaustive half inputs
    # do not inflate the matrix for every unrelated SIMD instruction.
    cases = [("frecpe h0,h1", 65536), ("frsqrte h0,h1", 65536),
             ("frecpx h0,h1", 65536), ("urecpe v0.2s,v1.2s", 1024),
             ("ursqrte v0.2s,v1.2s", 1024)]
    bodies = "".join(cli.function(f"estimate{i}", op+"\nret")
                     for i,(op,_) in enumerate(cases))
    cli.assemble("estimate", bodies, "armv8.2-a+fp16")
    rows = cli.export("estimate.o","estimate-src",profile="arm64+fp16")
    assert [r["symbol"] for r in rows] == [f"estimate{i}" for i in range(len(cases))]
    cpp = """
#include <array>
#include <cstdio>
#include "abcd/native/vector.h"
#include "abcd/arm64/floating.h"
using u64=unsigned long long;
struct RegisterState {
    std::array<std::array<u64,2>,32> vectors{};
    u64 fpcr=0, fpsr=0;
    void fp_trap(unsigned reason) {throw reason;}
};
"""
    cpp += "\n".join((cli.root/"estimate-src"/r["source"]).read_text() for r in rows)
    cpp += "\nvoid (*run[])(RegisterState&)={" + ",".join(r["id"] for r in rows) + "};\n"
    cpp += """
int main() {
    unsigned input[3];
    while (std::fread(input,4,3,stdin)==3) {
        RegisterState s;
        s.fpcr=input[1];
        s.vectors[1][0]=input[2];
        run[input[0]](s);
        std::fwrite(s.vectors[0].data(),8,1,stdout);
        std::fwrite(&s.fpsr,8,1,stdout);
    }
}
"""
    records = bytearray()
    for i,(_,count) in enumerate(cases):
        for control in ((0, 1<<22, 2<<22, 3<<22, (1<<19)|(1<<25)) if count==65536 else (0,)):
            for n in range(count):
                value = n if count==65536 else ((n>>1)<<23) | ((n&1)*0x7fffff)
                records.extend(struct.pack("<III",i,control,value))
    (cli.root/"estimate-input").write_bytes(records)
    (cli.root/"estimate-host.cc").write_text(cpp)
    include = Path(__file__).resolve().parents[2]/"include"
    cli.call("ccache",sys.argv[2],"-std=c++20","-O2","-I",str(include),
             "-c","estimate-host.cc","-o","estimate-host.o")
    cli.call(sys.argv[2],"estimate-host.o","-o","estimate-host")
    with (cli.root/"estimate-input").open("rb") as data:
        actual = subprocess.check_output([cli.root/"estimate-host"],stdin=data,cwd=cli.root)
    guest = """.text
.global _start
_start:
adr x20, functions
ldr x21, =inputs
ldr x22, =results
mov x23,x22
1:
ldp w0,w1,[x21],#8
ldr s1,[x21],#4
msr fpcr,x1
msr fpsr,xzr
ldr x2,[x20,x0,lsl #3]
blr x2
mrs x3,fpsr
str d0,[x23],#8
str x3,[x23],#8
cmp x21,x22
b.lo 1b
mov x0,#1
mov x1,x22
sub x2,x23,x22
mov x8,#64
svc #0
mov x0,#0
mov x8,#93
svc #0
.ltorg
.balign 16
functions:
"""
    guest += "".join(f".quad estimate{i}\n" for i in range(len(cases)))
    # The input end must match the first output byte exactly.
    guest += '.data\ninputs:\n.incbin "estimate-input"\nresults:\n'
    guest += f".skip {len(records)//12*16}\n"
    cli.assemble("estimate-guest",guest)
    cli.call("aarch64-linux-gnu-ld","-o","estimate-guest","estimate-guest.o","estimate.o")
    expected = subprocess.check_output(["qemu-aarch64","-cpu","max","estimate-guest"],cwd=cli.root)
    assert len(expected)==len(actual)==len(records)//12*16
    if actual!=expected:
        pos = next(i for i in range(len(actual)) if actual[i]!=expected[i])//16
        i,control,value = struct.unpack_from("<III",records,pos*12)
        raise AssertionError((cases[i][0],hex(control),hex(value),
                              struct.unpack_from("<QQ",expected,pos*16),
                              struct.unpack_from("<QQ",actual,pos*16)))
    print("Estimate differential:",len(records)//12,"executions")


def compare():
    forms = list(tables_and_constants()) + list(operations()) + list(shifts_and_copies()) + list(floating_operations(("2s","4s","2d")))
    forms.extend(indexed_integer())
    forms.extend(indexed_float("s"))
    forms.extend(indexed_float("d"))
    forms.extend(floating_conversions(("s","d","2s","4s","2d")))
    # Width conversions are baseline SIMD even when a lane is half precision.
    for src in (0,1):
        for half, narrow, wide in (("", "4h", "4s"), ("2", "8h", "4s"),
                                   ("", "2s", "2d"), ("2", "4s", "2d")):
            forms.append(f"fcvtl{half} v0.{wide},v{src}.{narrow}")
            forms.append(f"fcvtn{half} v0.{narrow},v{src}.{wide}")
            if wide == "2d":
                forms.append(f"fcvtxn{half} v0.{narrow},v{src}.{wide}")
        forms.append(f"fcvtxn s0,d{src}")
    forms.extend(floating_binary_and_masks(("s","d","2s","4s","2d")))
    for opcode in ("urecpe","ursqrte"):
        for shape in ("2s","4s"):
            for src in (0,1):
                forms.append(f"{opcode} v0.{shape},v{src}.{shape}")
    first_rdm = len(forms)
    forms.extend(rounding_products())
    first_dot = len(forms)
    forms.extend(byte_products(False))
    first_matrix = len(forms)
    forms.extend(byte_products(True))
    first_limited = len(forms)
    for shape in ("2s","4s","2d"):
        for opcode in ("frint32z","frint32x","frint64z","frint64x"):
            for source in (0,1):
                forms.append(f"{opcode} v0.{shape},v{source}.{shape}")
    first_half = len(forms)
    forms.extend(floating_binary_and_masks(("h","4h","8h")))
    forms.extend(floating_conversions(("h","4h","8h")))
    forms.extend(indexed_float("h"))
    forms.extend(floating_operations(("4h","8h")))
    forms.extend(["fmov v0.4h,#-0.125","fmov v0.8h,#31.0"])
    first_complex = len(forms)
    forms.extend(complex_operations())
    first_polynomial = len(forms)
    for n,m in ((1,2),(0,2),(1,0),(0,0)):
        for suffix,shape in (("","1d"),("2","2d")):
            forms.append(f"pmull{suffix} v0.1q,v{n}.{shape},v{m}.{shape}")
    first_logic = len(forms)
    for opcode in ("eor3", "bcax"):
        for n,m,a in ((0,1,2),(1,0,2),(1,2,0),(2,2,1),(1,2,2),(0,0,0)):
            forms.append(f"{opcode} v0.16b,v{n}.16b,v{m}.16b,v{a}.16b")
    for n,m in ((1,2),(0,2),(1,0),(0,0)):
        forms.append(f"rax1 v0.2d,v{n}.2d,v{m}.2d")
        for distance in (0,1,31,32,63):
            forms.append(f"xar v0.2d,v{n}.2d,v{m}.2d,#{distance}")
    first_widen = len(forms)
    forms.extend(widening_float_products())
    cli.assemble("packed", "".join(cli.function(f"packed{i}", body+"\nret")
                                   for i, body in enumerate(forms)), "armv8.5-a+fp16+dotprod+i8mm+crypto+sha3")
    baseline = cli.export("packed.o", "baseline", 3)
    assert len(baseline) == len(forms)
    for i,row in enumerate(baseline):
        expected = ("requires_fp16fml" if i >= first_widen else
                    "requires_sha3" if i >= first_logic else
                    "requires_pmull" if i >= first_polynomial else
                    "requires_fcma" if i >= first_complex else
                    "requires_fp16" if i >= first_half else
                    "requires_frintts" if i >= first_limited else
                    "requires_i8mm" if i >= first_matrix else
                    "requires_dotprod" if i >= first_dot else
                    "requires_rdm" if i >= first_rdm else None)
        assert row.get("refused") == expected, (forms[i],row)
    cli.assemble("widen_abi",cli.function("dirty","mov v15.16b,v2.16b\nfmlsl2 v0.2s,v0.2h,v15.h[7]\nret")+
                 cli.function("dirty_dest","fmlal v8.4s,v1.4h,v2.4h\nret"),"armv8.4-a+fp16")
    dirty = cli.export("widen_abi.o","widen-bounds",3,profile="arm64+fp16fml")
    assert len(dirty)==2 and all(r.get("refused")=="preserved_register_modified" for r in dirty)
    rows = cli.export("packed.o", "sources", profile="arm64+fp16+i8mm+dotprod+rdm+frintts+fcma+fp16fml+pmull+sha3")
    assert [r["symbol"] for r in rows] == [f"packed{i}" for i in range(len(forms))]
    rng = random.Random(0x5a64)
    vectors = [tuple(rng.getrandbits(64) for _ in range(6)) for _ in range(256)]
    for width in (8, 16, 32, 64):
        unit = ((1 << 64)-1)//((1 << width)-1)
        sign = unit << (width-1)
        # Inactive lanes must neither survive nor set QC in a scalar operation.
        vectors.append((0,0,sign & ~((1<<width)-1),sign,0,0))
        for a in (0, unit, sign-unit, sign, sign+unit, (1 << 64)-1):
            for b in (0, unit, sign, (1 << 64)-1):
                vectors.append((sign, unit, a, b, b, a))
    for width in (8,16,32):
        repeat = ((1<<64)-1)//((1<<(2*width))-1)
        for edge in (0, -(1<<(width-1)), (1<<(width-1))-1, (1<<width)-1):
            for delta in (-1,0,1):
                value = ((edge+delta) % (1<<(2*width))) * repeat
                vectors.append((1,2,value,value,0,0))
    for width in (8,16,32):
        unit = ((1 << 64)-1)//((1 << width)-1)
        low = (1 << (width-1))*unit
        high = low-unit
        # Negative odd differences, unsigned borrow and carry, and the
        # largest signed distance. Swap the upper and lower source halves.
        for a,b in ((low,high),(unit,low),(0,unit),(high,high),(low,low)):
            vectors.append(((1<<64)-1,unit,a,b,b,a))
    # The minimum squared saturates before accumulation. Subtracting one
    # through the accumulator must not undo the product saturation event.
    for width in (16,32):
        minimum = (1 << (width-1))*(((1<<64)-1)//((1<<width)-1))
        for acc in ((1<<64)-1,0,1):
            vectors.append((acc,acc,minimum,minimum,minimum,minimum))
    for width in (16,32):
        unit = ((1<<64)-1)//((1<<width)-1)
        sign = 1<<(width-1)
        for acc in (0,1,sign-1,sign,2*sign-1):
            for a,b in ((sign,sign),(1,sign//2),(2*sign-1,sign//2),(sign,sign-1)):
                vectors.append((acc*unit,acc*unit,a*unit,a*unit,b*unit,b*unit))
    for count in (-128,-65,-64,-33,-32,-17,-16,-9,-8,-1,0,1,8,16,32,64,127):
        shifted = (count & 255)*0x0101010101010101
        vectors.append((0,0,0x8080808080808080,0xffffffffffffffff,shifted,shifted))
    for index in range(0,256,16):
        lo,hi = struct.unpack("<2Q",bytes(range(index,index+16)))
        vectors.append((0x1122334455667788,0x8877665544332211,1,2,lo,hi))
    # Signaling and quiet payloads in different pairs distinguish a tree
    # reduction from a left fold when selecting a NaN.
    vectors.append((0,0,0x7fc000027fc00001,0x7fc000047f800003,0,0))
    vectors.append((0,0,0x7e047c037e027e01,0x7e087e077c067e05,0,0))
    # The extended product of zero and infinity is signed two in either
    # operand order. Also exercise infinity minus itself and NaN sign removal.
    for width, infinity in ((16,0x7c00),(32,0x7f800000),(64,0x7ff0000000000000)):
        sign = 1 << (width-1)
        repeat = ((1<<64)-1)//((1<<width)-1)
        # Exact cancellation, near cancellation and a product too large
        # for the destination until the reciprocal square-root step halves it.
        unit = 1 << {16:10,32:23,64:52}[width]
        two = sign >> 1
        one, three = two-unit, two+unit//2
        for left, right in ((two,one),(three,one),(one+1,three-2),
                            (infinity-1, two), (sign | (infinity-1), one+unit//2)):
            a,b = left*repeat,right*repeat
            vectors.extend([(42,77,a,b,b,a)]*4)
        for zero in (0, sign):
            for inf in (infinity, infinity | sign):
                z, x = zero*repeat, inf*repeat
                vectors.extend([(42,77,z,x,x,z),(42,77,x,x,x,(inf|1)*repeat)])
    # Signed zero, opposite signs with equal magnitudes, quiet and signaling NaNs.
    vectors.extend([(42,77,0x8000000000000000,0x3f800000bf800000,0,0xbf8000003f800000),
                    (42,77,0x7fc000007f800001,0xff8000007f800000,0,0),
                    (42,77,0x7e007c0180000000,0x3c00bc007c00fc00,0,0),
                    (42,77,0x7ff8000000000001,0x8000000000000000,0,0)])
    # Odd rounding must retain exact even results and force inexact low
    # bits, including tiny nonzero inputs and overflow in every FPCR mode.
    for lo,hi in ((0x3ff0000000000000,0x3ff0000000000001),
                  (0x3ff0000020000001,0xbff000001fffffff),
                  (1,0x7fefffffffffffff),(0x7ff0000000000001,0xfff0000000000000)):
        vectors.extend([(42,77,lo,hi,0,0)] * 4)
    # Tiny half factors, opposite signed zero and a signaling NaN against
    # a quiet addend. Vary FZ16 independently of FZ, DN and AHP.
    factors = 0x7c01000180017c00
    multiplier = 0x3c003c003c000000
    vectors.extend([(0x0000000180000000,0x7fc0004200000000,
                     factors,factors,multiplier,multiplier)]*64)
    (cli.root/"vectors").write_bytes(b"".join(struct.pack("<6Q", *row) for row in vectors))
    size = len(forms)*len(vectors)*24
    guest = [".text", ".global _start", "_start:", "adr x20,results"]
    for i in range(len(forms)):
        control = (["and x23,x22,#31", "lsl x23,x23,#22", "ubfx x24,x22,#5,#1",
                    "orr x23,x23,x24,lsl #19"] if i >= first_widen else
                   ["and x23,x22,#3", "lsl x23,x23,#22"])
        guest.extend(["adr x21,inputs", f"mov x22,#{len(vectors)}", "1:",
                      "ldp q0,q1,[x21],#32", "ldr q2,[x21],#16",
                      *control, "msr fpcr,x23",
                      "and x23,x22,#4", "lsl x23,x23,#25", "msr fpsr,x23", f"bl packed{i}",
                      "mrs x23,fpsr",
                      "str q0,[x20],#16", "str x23,[x20],#8", "subs x22,x22,#1", "b.ne 1b"])
    guest.extend(["mov x0,#1", "adr x1,results", f"ldr x2,={size}", "mov x8,#64",
                  "svc #0", "mov x0,#0", "mov x8,#93", "svc #0", ".ltorg", ".balign 16",
                  "inputs:", '.incbin "vectors"', ".bss", ".balign 16", "results:", f".skip {size}"])
    cli.assemble("oracle", "\n".join(guest)+"\n")
    cli.call("aarch64-linux-gnu-ld", "-static", "-o", "oracle", "oracle.o", "packed.o")
    expected = subprocess.check_output(["qemu-aarch64", "-cpu", "max", "oracle"], cwd=cli.root)
    cpp = """
#include <array>
#include <cstdio>
#include "abcd/native/vector.h"
#include "abcd/arm64/floating.h"
using u32=unsigned;
using u64=unsigned long long;
struct RegisterState {
    std::array<std::array<u64,2>,32> vectors{};
    u64 x0=0,fpcr=0, fpsr=1u<<27;
    void fp_trap(unsigned mask) {throw mask;}
};
"""
    cpp += "\n".join((cli.root/"sources"/r["source"]).read_text() for r in rows)
    cpp += "\nvoid (*run[])(RegisterState&)={" + ",".join(r["id"] for r in rows) + "};\n"
    convert = forms.index("fcvtzs v0.4s,v1.4s")
    root = forms.index("fsqrt v0.4s,v1.4s")
    precise = forms.index("frintx v0.4s,v1.4s")
    cpp += f"constexpr unsigned convert_index = {convert}, root_index = {root}, precise_index = {precise};\n"
    narrow = forms.index("fcvtxn2 v0.4s,v1.2d")
    cpp += f"constexpr unsigned narrow_index = {narrow};\n"
    equal = forms.index("fcmeq v0.4s,v1.4s,#0.0")
    greater = forms.index("fcmgt v0.4s,v1.4s,#0.0")
    cpp += f"constexpr unsigned eq_index = {equal}, gt_index = {greater};\n"
    extended = forms.index("fmulx v0.4s,v1.4s,v2.4s")
    cpp += f"constexpr unsigned extended_index = {extended};\n"
    division = forms.index("fdiv v0.4s,v1.4s,v2.4s")
    wide = forms.index("fmlal v0.4s,v1.4h,v2.4h")
    cpp += f"constexpr unsigned wide_index = {wide}, first_widen = {first_widen};\n"
    cpp += f"constexpr unsigned divide = {division}, count = {len(vectors)};\n"
    cpp += """
int main() {
    RegisterState wide;
    wide.fpcr=1u<<8;
    wide.vectors[0]={42,77};
    wide.vectors[1]={0x7c013c003c003c00ull,0};
    wide.vectors[2]={0x3c003c003c003c00ull,0};
    try {run[wide_index](wide); return 30;}
    catch(unsigned reason) {
        if(reason!=1 || wide.vectors[0][0]!=42 || wide.vectors[0][1]!=77) return 31;
    }
    RegisterState flush;
    flush.fpcr=(1u<<24)|(1u<<8);
    flush.fpsr=0;
    flush.vectors[1]={0x8000000100000001ull,0};
    flush.vectors[2]={0x7f8000007f800000ull,0};
    run[extended_index](flush);
    if(flush.vectors[0][0]!=0xc000000040000000ull || flush.vectors[0][1] ||
       flush.fpsr!=128) return 10;
    RegisterState trap;
    trap.vectors[0]={42,77};
    trap.vectors[1]={0x3f8000003f800000ull,0x3f8000003f800000ull};
    trap.vectors[2]={0x3f8000003f800000ull,0x3f800000};
    for (auto index : {root_index,precise_index,convert_index}) {
        const unsigned mask=index==precise_index ? 16 : 1;
        trap.fpcr=mask<<8;
        trap.vectors[1][1]=index==convert_index ? 0x7fc000003f800000ull :
            index==root_index ? 0xbf8000003f800000ull : 0x3fc000003f800000ull;
        try {run[index](trap); return 3;}
        catch(unsigned reason) {
            if(reason!=mask || trap.vectors[0][0]!=42 || trap.vectors[0][1]!=77) return 4;
        }
    }
    trap.fpcr=1u<<8;
    trap.vectors[1]={0,0x7fc0000000000000ull};
    run[eq_index](trap);
    if(trap.vectors[0][0]!=~0ull || trap.vectors[0][1]!=0xffffffffull) return 7;
    trap.vectors[0]={42,77};
    try {run[gt_index](trap); return 8;}
    catch(unsigned reason) {
        if(reason!=1 || trap.vectors[0][0]!=42 || trap.vectors[0][1]!=77) return 9;
    }
    trap.vectors[1]={0x3ff0000000000000ull,0x7ff0000000000001ull};
    try {run[narrow_index](trap); return 5;}
    catch(unsigned reason) {
        if(reason!=1 || trap.vectors[0][0]!=42 || trap.vectors[0][1]!=77) return 6;
    }
    trap.vectors[1]={0x3f8000003f800000ull,0x3f8000003f800000ull};
    trap.fpcr=1u<<9;
    try {run[divide](trap); return 1;}
    catch(unsigned reason) {
        if(reason!=2 || trap.vectors[0][0]!=42 || trap.vectors[0][1]!=77) return 2;
    }
    unsigned index = 0;
    for(auto fn:run) {
        const bool widening = index++ >= first_widen;
        std::rewind(stdin);
        unsigned remaining = count;
        u64 x[6];
        while(std::fread(x,8,6,stdin)==6) {
            RegisterState s;
            s.fpsr=(remaining & 4)<<25;
            s.fpcr=widening ? ((remaining & 31)<<22)|((remaining & 32)<<14)
                            : (remaining & 3)<<22;
            --remaining;
            for(unsigned i=0;i<3;++i) s.vectors[i]={x[2*i],x[2*i+1]};
            fn(s);
            std::fwrite(s.vectors[0].data(),8,2,stdout);
            std::fwrite(&s.fpsr,8,1,stdout);
        }
    }
}
"""
    (cli.root/"host.cc").write_text(cpp)
    include = Path(__file__).resolve().parents[2]/"include"
    cli.call("ccache", sys.argv[2], "-std=c++20", "-O2", "-I", str(include),
             "-c", "host.cc", "-o", "host.o")
    cli.call(sys.argv[2], "host.o", "-o", "host")
    with (cli.root/"vectors").open("rb") as data:
        actual = subprocess.check_output([cli.root/"host"], stdin=data, cwd=cli.root)
    assert len(actual) == len(expected) == size
    if actual != expected:
        pos = next(i for i in range(size) if expected[i] != actual[i]) // 24
        i, j = divmod(pos, len(vectors))
        raise AssertionError((forms[i], vectors[j], struct.unpack_from("<3Q", expected, pos*24),
                              struct.unpack_from("<3Q", actual, pos*24)))
    boundaries = {
        "mask_bad_double": (".inst 0x0e62e420", "unknown_encoding"),
        "mask_bad_zero": (".inst 0x0ee0c820", "unknown_encoding"),
        "widen_without_feature": (".inst 0x0e22ec20", "requires_fp16fml"),
        "widen_bad_size": (".inst 0x0e62ec20", "unknown_encoding"),
        "widen_bad_scalar": (".inst 0x5f820020", "unknown_encoding"),
        "fp8_index_without_feature": (".inst 0x4fc20020", "requires_fp8fma"),
        "fp8_invalid_scalar_index": (".inst 0x5fc20020", "unknown_encoding"),
        "mask_bad_equal": (".inst 0x0ea2e420", "unknown_encoding"),
        "mask_preserved": ("facgt v8.2d,v1.2d,v2.2d", "preserved_register_modified"),
        "mask_scalar_preserved": ("fcmle s8,s1,#0.0", "preserved_register_modified"),
        "reserved_fcvtl": (".inst 0x0ea17820", "unknown_encoding"),
        "reserved_fcvtn": (".inst 0x0ee16820", "unknown_encoding"),
        "reserved_fcvtxn": (".inst 0x2e216820", "unknown_encoding"),
        "dirty_fcvtl2": ("fcvtl2 v8.4s,v8.8h", "preserved_register_modified"),
        "dirty_fcvtn": ("fcvtn v8.2s,v1.2d", "preserved_register_modified"),
        "high_fcvtn2": ("fcvtn2 v8.8h,v8.4s", None),
        "high_fcvtxn2": ("fcvtxn2 v8.4s,v1.2d", None),
        "reserved_single_double_scvtf": (".inst 0x0e61d820", "unknown_encoding"),
        "reserved_single_double_fcvtzs": (".inst 0x0ee1b820", "unknown_encoding"),
        "reserved_byte_scvtf": (".inst 0x4f0de420", "unknown_encoding"),
        "reserved_byte_fcvtzu": (".inst 0x7f0dfc20", "unknown_encoding"),
        "reserved_single_double_fixed": (".inst 0x0f7de420", "unknown_encoding"),
        "reserved_single_double_abs": (".inst 0x0ee0f820", "unknown_encoding"),
        "reserved_single_double_round": (".inst 0x0e618820", "unknown_encoding"),
        "reserved_single_double_root": (".inst 0x2ee1f820", "unknown_encoding"),
        "reserved_single_double_limited": (".inst 0x2e61f820", "unknown_encoding"),
        "reserved_round_mode": (".inst 0x6ea18820", "unknown_encoding"),
        "reserved_half_round_mode": (".inst 0x6ef98820", "unknown_encoding"),
        "dirty_float_root": ("fsqrt v9.4s,v1.4s", "preserved_register_modified"),
        "saved_float_round": ("str d9,[sp,#-16]!\nfrintx v9.2d,v1.2d\nldr d9,[sp],#16", None),
        "shll_reserved_size": (".inst 0x2ee13820", "unknown_encoding"),
        "shll2_reserved_size": (".inst 0x6ee13820", "unknown_encoding"),
        "shll_reserved_scalar": (".inst 0x7e213820", "unknown_encoding"),
        "shll_reserved_u": (".inst 0x0e213820", "unknown_encoding"),
        "shll_dirty": ("shll v8.8h,v1.8b,#8", "preserved_register_modified"),
        "shll2_dirty": ("shll2 v8.2d,v8.4s,#32", "preserved_register_modified"),
        "shll2_saved": ("str d8,[sp,#-16]!\nshll2 v8.4s,v8.8h,#16\nldr d8,[sp],#16", None),
        "reserved_float": (".inst 0x0e62d420", "unknown_encoding"),
        "reserved_zip": (".inst 0x0ec23820", "unknown_encoding"),
        "reserved_ext": (".inst 0x2e024020", "unknown_encoding"),
        "reserved_reduce": (".inst 0x0eb1b820", "unknown_encoding"),
        "reserved_wide": (".inst 0x0ee20020", "unknown_encoding"),
        "reserved_short_matrix": (".inst 0x0e82a420", "unknown_encoding"),
        "reserved_scalar_dot": (".inst 0x5f82e020", "unknown_encoding"),
        "reserved_dot_size": (".inst 0x4f42e020", "unknown_encoding"),
        "bfloat_without_feature": (".inst 0x4fc2f020", "requires_bf16"),
        "bfloat_dot_without_feature": (".inst 0x4f42f020", "requires_bf16"),
        "bfloat_matrix_without_feature": (".inst 0x6e42ec20", "requires_bf16"),
        "reserved_short_bfloat_matrix": (".inst 0x2e42ec20", "unknown_encoding"),
        "reserved_scalar_bfloat": (".inst 0x5fc2f020", "unknown_encoding"),
        "reserved_round_byte": (".inst 0x2e028420", "unknown_encoding"),
        "reserved_round_double": (".inst 0x7ec28c20", "unknown_encoding"),
        "reserved_round_index": (".inst 0x6fc2f020", "unknown_encoding"),
        "dirty_round_high": ("sqrdmlsh h15,h1,v0.h[7]", "preserved_register_modified"),
        "dirty_matrix": ("usmmla v8.4s,v0.16b,v1.16b", "preserved_register_modified"),
        "dirty_dot": ("udot v12.2s,v0.8b,v1.4b[3]", "preserved_register_modified"),
        "reserved_short_frecpe": (".inst 0x0ee1d820", "unknown_encoding"),
        "reserved_short_frsqrte": (".inst 0x2ee1d820", "unknown_encoding"),
        "reserved_scalar_urecpe": (".inst 0x5ea1c820", "unknown_encoding"),
        "reserved_wide_ursqrte": (".inst 0x6ee1c820", "unknown_encoding"),
        "estimate_dirty": ("frecpe v8.4s,v1.4s", "preserved_register_modified"),
        "exponent_dirty": ("frecpx d8,d1", "preserved_register_modified"),
        "reserved_short_frecps": (".inst 0x0e62fc20", "unknown_encoding"),
        "reserved_short_frsqrts": (".inst 0x0ee2fc20", "unknown_encoding"),
        "reserved_scalar_divide": (".inst 0x7e22fc20", "unknown_encoding"),
        "reciprocal_dirty": ("frecps d8,d1,d2", "preserved_register_modified"),
        "root_step_dirty": ("frsqrts v8.4s,v1.4s,v2.4s", "preserved_register_modified"),
        "reserved_short_fmulx": (".inst 0x0e62dc20", "unknown_encoding"),
        "reserved_short_fabd": (".inst 0x2ee2d420", "unknown_encoding"),
        "reserved_indexed_fmulx_lane": (".inst 0x7fe29020", "unknown_encoding"),
        "reserved_indexed_fmulx_size": (".inst 0x6f429020", "unknown_encoding"),
        "extended_dirty": ("fmulx s8,s1,v2.s[3]", "preserved_register_modified"),
        "absolute_dirty": ("fabd v8.2d,v8.2d,v2.2d", "preserved_register_modified"),
        "reserved_indexed_byte": (".inst 0x0f028020", "unknown_encoding"),
        "reserved_indexed_d_mul": (".inst 0x4fc28020", "unknown_encoding"),
        "reserved_indexed_short_fp64": (".inst 0x0fc29020", "unknown_encoding"),
        "half_matrix_without_feature": (".inst 0x4ec2ec20", "requires_f16mm"),
        "wide_half_matrix_without_feature": (".inst 0x4e42ec20", "requires_f16f32mm"),
        "reserved_short_half_matrix": (".inst 0x0ec2ec20", "unknown_encoding"),
        "reserved_short_wide_half_matrix": (".inst 0x0e42ec20", "unknown_encoding"),
        "half_dot_indexed_without_feature": (".inst 0x4f429020", "requires_f16f32dot"),
        "half_dot_without_feature": (".inst 0x4e82fc20", "requires_f16f32dot"),
        "reserved_scalar_half_dot": (".inst 0x5f429020", "unknown_encoding"),
        "reserved_indexed_fp64_lane": (".inst 0x5fe29020", "unknown_encoding"),
        "reserved_scalar_indexed_mul": (".inst 0x5f428020", "unknown_encoding"),
        "reserved_scalar_indexed_long": (".inst 0x5f82a020", "unknown_encoding"),
        "dirty_indexed": ("sqdmlal2 v8.4s,v2.8h,v1.h[7]", "preserved_register_modified"),
        "dirty_indexed_float": ("fmla s15,s1,v31.s[3]", "preserved_register_modified"),
        "reserved_scalar_add": (".inst 0x5ea28420", "unknown_encoding"),
        "reserved_scalar_logic": (".inst 0x5e221c20", "unknown_encoding"),
        "reserved_scalar_shift": (".inst 0x5f200420", "unknown_encoding"),
        "reserved_scalar_immediate": (".inst 0x5f000420", "unknown_encoding"),
        "reserved_scalar_shrn": (".inst 0x5f088420", "unknown_encoding"),
        "reserved_scalar_xtn": (".inst 0x5e212820", "unknown_encoding"),
        "reserved_scalar_wide": (".inst 0x5e620020", "unknown_encoding"),
        "reserved_byte_double": (".inst 0x5e22d020", "unknown_encoding"),
        "reserved_doubleword_high": (".inst 0x4ee2b420", "unknown_encoding"),
        "dirty_scalar_narrow": ("sqxtn b8,h1", "preserved_register_modified"),
        "dirty_scalar_shift": ("sqrshrun h10,s0,#1", "preserved_register_modified"),
        "dirty_double": ("sqdmlsl2 v15.2d,v2.4s,v1.4s", "preserved_register_modified"),
        "reserved_scalar_abs": (".inst 0x5ea0b820", "unknown_encoding"),
        "reserved_scalar_compare": (".inst 0x7ea09820", "unknown_encoding"),
        "reserved_short_abs": (".inst 0x0ee0b820", "unknown_encoding"),
        "reserved_rev16": (".inst 0x4e601820", "unknown_encoding"),
        "reserved_rev32": (".inst 0x6ea00820", "unknown_encoding"),
        "reserved_cnt": (".inst 0x4e605820", "unknown_encoding"),
        "reserved_clz": (".inst 0x6ee04820", "unknown_encoding"),
        "reserved_less": (".inst 0x6e20a820", "unknown_encoding"),
        "dirty_scalar": ("sqneg b8,b1", "preserved_register_modified"),
        "dirty_mixed_add": ("usqadd v15.4s,v3.4s", "preserved_register_modified"),
        "reserved_pair_sum": (".inst 0x5eb1b820", "unknown_encoding"),
        "reserved_widen_pair": (".inst 0x4ee02820", "unknown_encoding"),
        "reserved_add_high": (".inst 0x4ee24020", "unknown_encoding"),
        "reserved_sub_wide": (".inst 0x6ee23020", "unknown_encoding"),
        "dirty_pair": ("sadalp v10.2d,v1.4s", "preserved_register_modified"),
        "dirty_wide_left": ("usubw2 v11.8h,v2.8h,v1.16b", "preserved_register_modified"),
        "high_only": ("raddhn2 v8.16b,v8.8h,v2.8h", None),
        "dirty_low": ("rsubhn v8.2s,v8.2d,v2.2d", "preserved_register_modified"),
        "dirty_reduce": ("addv b15,v0.8b", "preserved_register_modified"),
        "dirty_wide": ("smull2 v10.2d,v1.4s,v2.4s", "preserved_register_modified"),
        "narrow_high": ("sqxtn2 v8.16b,v1.8h", None),
        "narrow_low": ("sqxtn v8.8b,v1.8h", "preserved_register_modified"),
        "reserved_narrow": (".inst 0x0ee12820", "unknown_encoding"),
        "insert_preserves_low": ("ins v8.h[4],w0", None),
        "insert_low": ("ins v8.h[3],w0", "preserved_register_modified"),
        "extract_preserved": ("smov x19,v0.b[1]", "preserved_register_modified"),
        "complex_byte": (".inst 0x2e02c420", "unknown_encoding"),
        "complex_short_double": (".inst 0x2ec2d420", "unknown_encoding"),
        "complex_half_index": (".inst 0x2f421820", "unknown_encoding"),
        "complex_short_single": (".inst 0x2f821020", "unknown_encoding"),
        "complex_single_index": (".inst 0x6fa21020", "unknown_encoding"),
        "complex_half": (".inst 0x2e42e420", "requires_fp16"),
        "complex_dirty": ("fcmla v8.4s,v8.4s,v2.s[1],#180", "preserved_register_modified"),
        "reserved_dup": (".inst 0x0e080420", "unknown_encoding"),
        "high_narrow_shift": ("sqrshrun2 v9.16b,v1.8h,#8", None),
        "low_narrow_shift": ("sqrshrun v9.8b,v1.8h,#8", "preserved_register_modified"),
        "shift_neighbor": (".inst 0x0f085c20", "unknown_encoding"),
        "reserved_shift": (".inst 0x0f405420", "unknown_encoding"),
        "reserved_double_immediate": (".inst 0x2f03f600", "unknown_encoding"),
        "reserved_half_immediate": (".inst 0x6f03fe00", "unknown_encoding"),
        "dirty_table": ("tbl v15.8b,{v1.16b},v2.8b", "preserved_register_modified"),
        "reserved_single": (".inst 0x0ee28420", "unknown_encoding"),
        "dirty_polynomial": ("pmull2 v8.8h,v1.16b,v2.16b", "preserved_register_modified"),
        "missing_pmull": (".inst 0x4ee2e020", "requires_pmull"),
        "reserved_polynomial": (".inst 0x0ea2e020", "unknown_encoding"),
        "reserved_multiply": (".inst 0x4ee29c20", "unknown_encoding"),
        "reserved_halving": (".inst 0x4ee20420", "unknown_encoding"),
        "reserved_difference": (".inst 0x6ee27420", "unknown_encoding"),
        "reserved_accumulate": (".inst 0x4ee25020", "unknown_encoding"),
        "dirty_accumulate": ("sabal2 v8.8h,v1.16b,v2.16b", "preserved_register_modified"),
        "reserved_max": (".inst 0x4ee26420", "unknown_encoding"),
        "dirty": ("add v8.2d,v0.2d,v1.2d", "preserved_register_modified"),
        "saved": ("str d8,[sp,#-16]!\nadd v8.2d,v0.2d,v1.2d\nldr d8,[sp],#16", None),
    }
    cli.assemble("boundary", "".join(cli.function(name, body+"\nret")
                                     for name, (body, _) in boundaries.items()), "armv8.6-a")
    results = cli.export("boundary.o", "bounds", 3, profile="arm64+dotprod+i8mm+rdm+fcma")
    assert len(results) == len(boundaries)
    for row in results:
        assert row.get("refused") == boundaries[row["symbol"]][1], row
    cli.record_differential("packed.o", rows, baseline, len(vectors))
    print("Vector differential:", len(forms), "functions,", size//24, "executions")


if __name__ == "__main__":
    cli.cli = Path(sys.argv[1]).resolve()
    for tool in ("ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld", "qemu-aarch64"):
        if not shutil.which(tool):
            print("missing", tool)
            sys.exit(77)
    with tempfile.TemporaryDirectory() as work:
        cli.root = Path(work)
        absolute_extrema.verify(sys.argv[2])
        float8_execution.verify(sys.argv[2])
        float8_products.verify(sys.argv[2])
        bfloat_execution.verify(sys.argv[2])
        half_dot.verify(sys.argv[2])
        packed_lookup.verify(sys.argv[2])
        vector_transform.verify()
        estimate_boundaries()
        compare()
