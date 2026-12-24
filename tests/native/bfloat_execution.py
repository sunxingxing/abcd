# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Direct BFCVT and BFCVTN{2} execution differential."""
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
        yield struct.pack("<QQ4IQ", 123, 456, *values, control)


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
  void fp_trap(unsigned bit) { throw bit; }
};
void run(void (*fn)(RegisterState&), unsigned dst, u64 snan) {
  RegisterState trapped;
  trapped.fpcr=1u<<8;
  trapped.vectors[1][0]=snan;
  trapped.vectors[0]={1,2};
  auto prior=trapped.vectors;
  try { fn(trapped); std::abort(); } catch(unsigned reason) { assert(reason==1); }
  assert(prior==trapped.vectors && trapped.fpsr==(1u<<27));
  for (unsigned i=0;i<4096;i++) {
    RegisterState s;
    assert(std::fread(&s.vectors[0],16,2,stdin)==2);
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
    for row, (word, _, dst) in zip(rows, cases):
        code += f"run({row['id']},{dst},0x7f800001);\n"
        program.extend(["adr x1,inputs", "mov x3,#4096", "1: ldp q0,q1,[x1],#32",
                        "ldr x4,[x1],#8", "msr fpcr,x4", "mrs x6,fpcr", "cmp x4,x6",
                        "b.ne unsupported", "msr fpsr,x5", f".inst {word:#x}", "mrs x4,fpsr",
                        f"str q{dst},[x2],#16", "str x4,[x2],#8", "subs x3,x3,#1", "b.ne 1b"])
    size = len(cases)*4096*24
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
        assert actual[i:i+24] == expected[i:i+24], (cases[i//24//4096], i//24%4096,actual[i:i+24].hex(),expected[i:i+24].hex())
    cli.record_differential("bfloat.o", rows, off, 4096)
    print("BF16 conversions against QEMU:", size//24)
