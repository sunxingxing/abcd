# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Differential for magnitude extrema against normalized inputs and FMIN/FMAX."""
from pathlib import Path
import random
import struct
import subprocess

import elf_cli as cli


def forms():
    for bits, base in ((16, 0x0ec21c20), (32, 0x0ea2dc20), (64, 0x0ee2dc20)):
        for width in (64, 128):
            if width == bits:
                continue
            shape = str(width//bits) + {16:"h", 32:"s", 64:"d"}[bits]
            for minimum in (0, 1):
                op = "min" if minimum else "max"
                for dst in (0, 1, 2):
                    word = base | (width == 128) << 30 | minimum << 29 | dst
                    asm = f"fa{op} v{dst}.{shape},v1.{shape},v2.{shape}"
                    yield word, asm, bits, dst, f"f{op} v0.{shape},v1.{shape},v2.{shape}"


def inputs(bits):
    rng = random.Random(31415)
    sign = 1 << (bits-1)
    unit = 1 << {16:10, 32:23, 64:52}[bits]
    inf = sign-unit
    edge = [0, sign, 1, sign+1, unit-1, unit, sign+unit, inf-1,
            inf, sign+inf, inf+1, sign+inf+2, inf+unit//2+3, sign+inf+unit//2+4]
    # The reference clears signs on numbers only. Preserve NaN sign,
    # signaling state and payload. FZ, FZ16, FIZ and AH are ignored.
    for n in range(512):
        control = ((n & 1) << 25) | ((n & 2) << 23) | ((n & 4) << 17) | ((n >> 3) & 3)
        pair = bytearray()
        normalized = bytearray()
        for src in range(2):
            for lane in range(128//bits):
                i = (n//2 + lane*13) % (len(edge)**2)
                value = edge[i//len(edge) if src else i%len(edge)] if n < 392 else rng.getrandbits(bits)
                number = value % sign
                pair.extend(value.to_bytes(bits//8, "little"))
                normalized.extend((value if number > inf else number).to_bytes(bits//8, "little"))
        yield pair + struct.pack("<Q", control), normalized + struct.pack("<Q", control & (1 << 25))


HOST = """
#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include "abcd/arm64/floating.h"
#include "abcd/native/vector.h"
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
  for (unsigned i=0;i<512;i++) {
    RegisterState s;
    s.vectors[0]={123,456};
    assert(std::fread(&s.vectors[1],16,2,stdin)==2);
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
    cli.check_assembler(cases, "armv9.5-a+faminmax")
    cli.assemble("absolute", "".join(cli.function(f"absolute{i}", f".inst {word:#x}\nret")
                                      for i, (word, *_) in enumerate(cases)))
    off = cli.export("absolute.o", "absolute-off", 3, profile="arm64+fp16")
    assert len(off) == len(cases) and all(r.get("refused") == "requires_faminmax" for r in off)
    rows = cli.export("absolute.o", "absolute-on", profile="arm64+faminmax")
    assert [r["symbol"] for r in rows] == [f"absolute{i}" for i in range(len(cases))]
    code = HOST + "\n".join((cli.root/"absolute-on"/r["source"]).read_text() for r in rows)
    code += "\nint main(){\n"
    data, reference = bytearray(), bytearray()
    program = [".global _start", "_start:", "adr x1,inputs", "adr x2,results", "mov x5,#0x8000000"]
    for row, (_, _, bits, dst, op) in zip(rows, cases):
        snan = {16:0x7c01, 32:0x7f800001, 64:0x7ff0000000000001}[bits]
        code += f"run({row['id']},{dst},{snan}ull);\n"
        for source, normalized in inputs(bits):
            data.extend(source)
            reference.extend(normalized)
        program.extend(["mov x3,#512", "1: ldp q1,q2,[x1],#32", "ldr x4,[x1],#8",
                        "msr fpcr,x4", "msr fpsr,x5", op, "mrs x4,fpsr", "str q0,[x2],#16",
                        "str x4,[x2],#8", "subs x3,x3,#1", "b.ne 1b"])
    size = len(cases)*512*24
    program.extend(["mov x0,#1", "adr x1,results", f"ldr x2,={size}", "mov x8,#64",
                    "svc #0", "mov x0,#0", "mov x8,#93", "svc #0", ".ltorg", ".balign 16",
                    'inputs: .incbin "absolute.bin"', ".bss", ".balign 16", f"results: .skip {size}"])
    (cli.root/"absolute.bin").write_bytes(reference)
    cli.assemble("absolute_ref", "\n".join(program)+"\n", "armv8.2-a+fp16")
    cli.call("aarch64-linux-gnu-ld","-static","absolute_ref.o","-o","absolute_ref")
    expected = subprocess.check_output(["qemu-aarch64","-cpu","max","absolute_ref"],cwd=cli.root)
    (cli.root/"absolute.cc").write_text(code+"}\n")
    include = Path(__file__).resolve().parents[2]/"include"
    cli.call("ccache",compiler,"-std=c++20","-O2","-I",str(include),"-c","absolute.cc","-o","absolute_host.o")
    cli.call(compiler,"absolute_host.o","-o","absolute_host")
    actual = subprocess.check_output([cli.root/"absolute_host"],cwd=cli.root,input=data)
    assert len(actual) == len(expected) == size
    for i in range(0, size, 24):
        assert actual[i:i+24] == expected[i:i+24], (cases[i//24//512], i//24%512)
    cli.record_differential("absolute.o", rows, off, 512, oracle="qemu_sequence")
    print("Absolute extrema against normalized FMIN/FMAX:", size//24)
