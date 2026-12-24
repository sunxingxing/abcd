# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Direct BF16 conversion and widening fused product differentials."""
from pathlib import Path
import random
import struct
import subprocess

import elf_cli as cli


def forms():
    for dst in (0, 1):
        yield 0x1e634020 | dst, f"bfcvt h{dst},s1", dst
        yield 0x0ea16820 | dst, f"bfcvtn v{dst}.4h,v1.4s", dst
        yield 0x4ea16820 | dst, f"bfcvtn2 v{dst}.8h,v1.4s", dst

    for dst in (0, 1, 2):
        yield 0x6e42ec20 | dst, f"bfmmla v{dst}.4s,v1.8h,v2.8h", dst
        for q in (0, 1):
            asm = f"bfdot v{dst}.{2 << q}s,v1.{4 << q}h,v2"
            yield 0x2e42fc20 | (q << 30) | dst, asm + f".{4 << q}h", dst
            for pair in range(4):
                word = 0x0f42f020 | (q << 30) | ((pair & 2) << 10) | ((pair & 1) << 21)
                yield word | dst, asm + f".2h[{pair}]", dst

    for top, suffix in enumerate(("b", "t")):
        for dst in (0, 1, 2):
            asm = f"bfmlal{suffix} v{dst}.4s,v1.8h,v2"
            yield 0x2ec2fc20 | (top << 30) | dst, asm + ".8h", dst
            for lane in range(8):
                word = 0x0fc2f020 | (top << 30) | ((lane & 4) << 9) | ((lane & 3) << 20)
                yield word | dst, asm + f".h[{lane}]", dst


def inputs():
    rng = random.Random(31415)
    edges = [0, 1, 0x8000, 0x10000, 0x7fffff, 0x800000, 0x3f807fff,
             0x3f808000, 0x3f808001, 0x3f818000, 0x7f7fffff, 0x7f800000,
             0x7f800001, 0x7fa31234, 0x7fc01234, 0x7fffffff]
    # Cross each edge with AH, NEP, FIZ, rounding, FZ, DN and AHP.
    for n in range(4096):
        control = (n & 7) | ((n & 0xf8) << 19) | (((n >> 8) & 1) << 19)
        values = [edges[(n//256 + i) % 16] | ((((n >> 3)+i) & 1) << 31)
                  if i < 2 else rng.getrandbits(32) for i in range(4)]
        # Exercise cancellation, signed zeros, invalid products, different
        # NaN payloads and subnormals in both factors and the accumulator.
        edge = [0, 0x8000, 1, 0x80, 0x3f80, 0xbf80, 0x7f7f, 0x7f80,
                0xff80, 0x7f81, 0xffc2, 0x7fff]
        acc = [edge[(n//8 + i) % len(edge)] << 16 if i < 2 else rng.getrandbits(32)
               for i in range(4)]
        right = [edge[(n//64 + i) % len(edge)] if i < 4 else rng.getrandbits(16)
                 for i in range(8)]
        # With AH, min normal times (1 - 2^-25) ties up to min normal.
        # A slightly larger subtraction must flush even if rounding with
        # subnormal precision would have produced a normal value.
        if n in (2, 10, 18):
            acc = [0x00800000] * 4
            values[2:] = [0x00800080] * 2
            right = [{2: 0xb2ff, 10: 0xb300, 18: 0xb301}[n]] * 8
        if n == 3:
            # Opposite products outside the FP32 range cancel in EBF mode.
            acc = [0x3f800000] * 4
            values[2:] = [0xff7f7f7f] * 2
            right = [0x7f7f] * 8
        # Vary EBF independently of all other FPCR bits and operands.
        for mode in (0, 1 << 13):
            yield struct.pack("<8I8HQ", *acc, *values, *right, control | mode)


HOST = """
#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include "abcd/arm64/floating.h"
#include "abcd/native/vector.h"
using u32 = unsigned;
using u64 = unsigned long long;
struct RegisterState {
  std::array<std::array<u64,2>,32> vectors{};
  u64 fpcr=0, fpsr=1u<<27;
  bool fp_merging() const { return fpcr & 4; }
  void fp_trap(unsigned bit) { throw bit; }
};
void run(void (*fn)(RegisterState&), unsigned dst, bool dot) {
  RegisterState trapped;
  trapped.fpcr=1u<<8;
  trapped.vectors[1][0]=0x7f817f81;
  trapped.vectors[0]={1,2};
  auto prior=trapped.vectors;
  if (dot) {
    fn(trapped);
    assert(trapped.fpsr==(1u<<27));
  } else {
    try { fn(trapped); std::abort(); } catch(unsigned reason) { assert(reason==1); }
    assert(prior==trapped.vectors && trapped.fpsr==(1u<<27));
  }
  for (unsigned i=0;i<8192;i++) {
    RegisterState s;
    assert(std::fread(&s.vectors[0],16,3,stdin)==3);
    assert(std::fread(&s.fpcr,8,1,stdin)==1);
    auto before=s;
    fn(s);
    before.vectors[dst]=s.vectors[dst];
    assert(before.vectors==s.vectors && before.fpcr==s.fpcr);
    std::fwrite(&s.vectors[dst],16,1,stdout);
    std::fwrite(&s.fpsr,8,1,stdout);
  }
}
"""


def verify(compiler):
    cases = list(forms())
    cli.check_assembler(cases, "armv8.6-a+bf16")
    cli.assemble("bfloat", "".join(cli.function(f"bfloat{i}", f".inst {word:#x}\nret")
                                      for i, (word, *_) in enumerate(cases)))
    off = cli.export("bfloat.o", "bfloat-off", 3, profile="arm64+fp16")
    assert len(off) == len(cases) and all(r.get("refused") == "requires_bf16" for r in off)
    rows = cli.export("bfloat.o", "bfloat-on", profile="arm64+bf16")
    assert [r["symbol"] for r in rows] == [f"bfloat{i}" for i in range(len(cases))]
    code = HOST + "\n".join((cli.root/"bfloat-on"/r["source"]).read_text() for r in rows)
    code += "\nint main(){\n"
    data = b"".join(inputs())
    program = [".global _start", "_start:", "adr x2,results", "mov x5,#0x8000000"]
    for row, (word, asm, dst) in zip(rows, cases):
        dot = int(asm.startswith(("bfdot", "bfmmla")))
        code += f"run({row['id']},{dst},{dot});\n"
        program.extend(["adr x1,inputs", "mov x3,#8192", "1: ldp q0,q1,[x1],#32",
                        "ldr q2,[x1],#16",
                        "ldr x4,[x1],#8", "msr fpcr,x4", "mrs x6,fpcr", "cmp x4,x6",
                        "b.ne unsupported", "msr fpsr,x5", f".inst {word:#x}", "mrs x4,fpsr",
                        f"str q{dst},[x2],#16", "str x4,[x2],#8", "subs x3,x3,#1", "b.ne 1b"])
    size = len(cases)*8192*24
    program.extend(["mov x0,#1", "adr x1,results", f"ldr x2,={size}", "mov x8,#64",
                    "svc #0", "mov x0,#0", "mov x8,#93", "svc #0", "unsupported: mov x0,#1", "svc #0", ".ltorg", ".balign 16",
                    'inputs: .incbin "bfloat.bin"', ".bss", ".balign 16", f"results: .skip {size}"])
    (cli.root/"bfloat.bin").write_bytes(data)
    cli.assemble("bfloat_ref", "\n".join(program)+"\n", "armv8.2-a+fp16")
    cli.call("aarch64-linux-gnu-ld","-static","bfloat_ref.o","-o","bfloat_ref")
    expected = subprocess.check_output(["qemu-aarch64","-cpu","max","bfloat_ref"],cwd=cli.root)
    (cli.root/"bfloat.cc").write_text(code+"}\n")
    include = Path(__file__).resolve().parents[2]/"include"
    cli.call("ccache",compiler,"-std=c++20","-O2","-I",str(include),"-c","bfloat.cc","-o","bfloat_host.o")
    cli.call(compiler,"bfloat_host.o","-o","bfloat_host")
    actual = subprocess.check_output([cli.root/"bfloat_host"],cwd=cli.root,input=data*len(cases))
    assert len(actual) == len(expected) == size
    for i in range(0, size, 24):
        assert actual[i:i+24] == expected[i:i+24], (
            cases[i//24//8192], i//24%8192, actual[i:i+24].hex(), expected[i:i+24].hex())
    cli.record_differential("bfloat.o", rows, off, 8192)
    print("BF16 conversions and products against QEMU:", size//24)
