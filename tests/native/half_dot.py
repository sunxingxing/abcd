# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""FDOT and FMMLA against independently arranged guest arithmetic."""
from pathlib import Path
import random
import struct
import subprocess

import elf_cli as cli


def forms():
    for q in range(2):
        for index in (None, 0, 1, 2, 3):
            for dst in range(3):
                if index is None:
                    word = 0x0e82fc20
                    right = f"v2.{4 << q}h"
                else:
                    word = 0x0f429020 | (index & 1) << 21 | (index & 2) << 10
                    right = f"v2.2h[{index}]"
                asm = f"fdot v{dst}.{2 << q}s,v1.{4 << q}h,{right}"
                yield word | q << 30 | dst, asm, q, index, dst


def inputs(q, index, dst):
    rng = random.Random(314159)
    edge = (0, 0x8000, 1, 0x8001, 1023, 1024, 0x3c00, 0xbc00, 0x7bff, 0xfbff,
            0x7c00, 0xfc00)
    for n in range(256):
        control = ((n & 3) << 22) | ((n & 4) << 17) | ((n & 8) << 22) | ((n & 16) << 22)
        operands = [edge[(n + 3*i) % len(edge)] if n < 64 else
                    rng.randrange(0x7c00) | rng.randrange(2) << 15 for i in range(16)]
        state = struct.pack("<4I16HQ", *(rng.getrandbits(32) for _ in range(4)),
                            *operands, control)
        # Select the actual pre-write accumulator, including register aliases.
        # Zero unused lanes so the guest cannot raise spurious exceptions.
        acc = state[16*dst:16*dst+16]
        if not q:
            acc = acc[:8] + bytes(8)
        def expand(raw):
            if control & (1 << 19) and raw & 0x7fff < 1024:
                raw &= 0x8000
            return struct.unpack("<e", struct.pack("<H", raw))[0]
        pairs = []
        for lane in range(4):
            pos = 8 + 2*(lane if index is None else index)
            pairs.append([expand(operands[i]) for i in (2*lane, 2*lane+1, pos, pos+1)]
                         if q or lane < 2 else [0.0]*4)
        yield state, acc + struct.pack("<16fQ", *(v for col in zip(*pairs) for v in col), control)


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
void run(void (*fn)(RegisterState&), unsigned dst) {
  RegisterState s;
  s.fpcr=1u<<8;
  s.vectors[1][0]=0x7c01;
  auto prior=s.vectors;
  try { fn(s); std::abort(); } catch(unsigned bit) { assert(bit==1); }
  assert(prior==s.vectors && s.fpsr==(1u<<27));
  for (unsigned i=0;i<256;++i) {
    RegisterState t;
    assert(std::fread(t.vectors.data(),16,3,stdin)==3);
    assert(std::fread(&t.fpcr,8,1,stdin)==1);
    auto before=t;
    fn(t);
    before.vectors[dst]=t.vectors[dst];
    assert(before.vectors==t.vectors && before.fpcr==t.fpcr);
    std::fwrite(&t.vectors[dst],16,1,stdout);
    std::fwrite(&t.fpsr,8,1,stdout);
  }
}
"""


def verify_dot(compiler):
    cases = list(forms())
    cli.check_assembler(cases, "armv9.6-a+f16f32dot")
    cli.assemble("half_dot", "".join(cli.function(f"dot{i}", f".inst {word:#x}\nret")
                                    for i, (word, *_) in enumerate(cases)))
    off = cli.export("half_dot.o", "dot-off", 3, profile="arm64+fp16+bf16")
    assert len(off) == len(cases) and all(r.get("refused") == "requires_f16f32dot" for r in off)
    rows = cli.export("half_dot.o", "dot-on", profile="arm64+f16f32dot")
    assert [r["symbol"] for r in rows] == [f"dot{i}" for i in range(len(cases))]
    code = HOST + "\n".join((cli.root/"dot-on"/r["source"]).read_text() for r in rows)
    code += """
int main() {
  RegisterState s;
  // Quiet NaN suppresses 0 * infinity. Signaling NaN in the second
  // left half takes priority over the first right half's signaling NaN.
  assert(abcd::arm64::HalfDotAdd(s,0xfe010000,0x3c007c00,0)==0xffc02000);
  assert(s.fpsr==(1u<<27));
  assert(abcd::arm64::HalfDotAdd(s,0x7c027e01,0x3c00fc03,0)==0x7fc04000);
  assert(s.fpsr==((1u<<27)|1));
"""
    data, ref = bytearray(), bytearray()
    for row, (_, _, q, index, dst) in zip(rows, cases):
        code += f"run({row['id']},{dst});\n"
        for state, expanded in inputs(q, index, dst):
            data.extend(state)
            ref.extend(expanded)
    compare(compiler, cases, code, data, ref, "4s", False)
    cli.record_differential("half_dot.o", rows, off, 256, oracle="qemu_sequence")


def matrix_inputs(wide, dst):
    rng = random.Random(1234)
    for n in range(256):
        control = ((n & 3) << 22) | ((n & 4) << 17) | ((n & 8) << 22) | ((n & 16) << 22)
        # Exact cancellation leaves a tiny original accumulator. Adding
        # that accumulator first would lose it in round-to-nearest mode.
        if n == 0:
            left = [0x3c00, 0, 0x3c00, 0]*2 if wide else [0x3c00]*8
            right = [0x3c00, 0, 0xbc00, 0]*2 if wide else [0x3c00, 0xbc00]*4
            acc = struct.pack("<4I", *([0x30800000]*4)) if wide else struct.pack("<8H", *([1]*8))
        else:
            def operand():
                return rng.randrange(0x7c01) | (rng.randrange(2) << 15) if wide else rng.getrandbits(16)
            left, right = [operand() for _ in range(8)], [operand() for _ in range(8)]
            acc = struct.pack("<4I", *(rng.getrandbits(32) for _ in range(4)))
        state = acc + struct.pack("<16HQ", *left, *right, control)
        ref = bytearray(state[dst*16:dst*16+16])
        # Form a batch for each reduction term, in output row-major order.
        # The guest computes every multiply and both levels of addition.
        def pack(values):
            if not wide:
                return struct.pack("<8H", *values)
            if control & (1 << 19):
                values = [v & 0x8000 if (v & 0x7fff) < 1024 else v for v in values]
            return struct.pack("<4f", *struct.unpack("<4e", struct.pack("<4H", *values)))
        for start in ([0, 2] if wide else [0]):
            for source, positions in ((left, [0,0,4,4] if wide else [0,0,2,2,4,4,6,6]),
                                      (right, [0,4,0,4] if wide else [0,2,0,2,4,6,4,6])):
                for offset in (start, start+1):
                    ref.extend(pack([source[i+offset] for i in positions]))
        yield state, ref + struct.pack("<Q", control)


def verify_matrix(compiler, wide):
    feature = "f16f32mm" if wide else "f16mm"
    shape = "4s" if wide else "8h"
    base = 0x4e42ec20 if wide else 0x4ec2ec20
    cases = [(base | i, f"fmmla v{i}.{shape},v1.8h,v2.8h") for i in range(3)]
    cli.check_assembler(cases, "armv9.6-a+" + feature)
    cli.assemble(feature, "".join(cli.function(f"matrix{i}", f".inst {word:#x}\nret")
                                  for i, (word, _) in enumerate(cases)))
    obj = feature + ".o"
    off = cli.export(obj, feature+"-off", 3, profile="arm64+fp16+f16f32dot")
    assert len(off) == 3 and all(r.get("refused") == "requires_"+feature for r in off)
    rows = cli.export(obj, feature+"-on", profile="arm64+"+feature)
    assert [r["symbol"] for r in rows] == [f"matrix{i}" for i in range(3)]
    code = HOST + "\n".join((cli.root/(feature+"-on")/r["source"]).read_text() for r in rows)
    code += "\nint main() {\n"
    data, ref = bytearray(), bytearray()
    for dst, row in enumerate(rows):
        code += f"run({row['id']},{dst});\n"
        for state, expanded in matrix_inputs(wide, dst):
            data.extend(state)
            ref.extend(expanded)
    compare(compiler, cases, code, data, ref, shape, wide)
    cli.record_differential(obj, rows, off, 256, oracle="qemu_sequence")


def compare(compiler, cases, code, data, ref, shape, wide):
    count = len(cases)*256
    extra_load = "ldp q5,q6,[x1],#32\n  ldp q7,q8,[x1],#32" if wide else ""
    extra_sum = """fmul v5.4s,v5.4s,v7.4s
  fmul v6.4s,v6.4s,v8.4s
  fadd v5.4s,v5.4s,v6.4s
  fadd v1.4s,v1.4s,v5.4s""" if wide else ""
    (cli.root/"dot.bin").write_bytes(ref)
    cli.assemble("dot_ref", f""".global _start
_start:
  adr x1,inputs
  adr x2,results
  mov x3,#{count}
  mov x5,#0x8000000
1:
  ldr q0,[x1],#16
  ldp q1,q2,[x1],#32
  ldp q3,q4,[x1],#32
  {extra_load}
  ldr x4,[x1],#8
  msr fpcr,x4
  msr fpsr,x5
  fmul v1.{shape},v1.{shape},v3.{shape}
  fmul v2.{shape},v2.{shape},v4.{shape}
  fadd v1.{shape},v1.{shape},v2.{shape}
  {extra_sum}
  fadd v0.{shape},v0.{shape},v1.{shape}
  mrs x4,fpsr
  str q0,[x2],#16
  str x4,[x2],#8
  subs x3,x3,#1
  b.ne 1b
  mov x0,#1
  adr x1,results
  ldr x2,={24*count}
  mov x8,#64
  svc #0
  mov x0,#0
  mov x8,#93
  svc #0
  .ltorg
  .balign 16
inputs: .incbin "dot.bin"
.bss
.balign 16
results: .skip {24*count}
""", "armv8.2-a+fp16")
    cli.call("aarch64-linux-gnu-ld","-static","dot_ref.o","-o","dot_ref")
    expected = subprocess.check_output(["qemu-aarch64","-cpu","max","dot_ref"], cwd=cli.root)
    (cli.root/"dot.cc").write_text(code+"}\n")
    include = Path(__file__).resolve().parents[2]/"include"
    cli.call("ccache",compiler,"-std=c++20","-O2","-I",str(include),"-c","dot.cc","-o","dot.o")
    cli.call(compiler,"dot.o","-o","dot")
    actual = subprocess.check_output([cli.root/"dot"], cwd=cli.root, input=data)
    assert len(actual) == len(expected) == count*24
    for i in range(0, count*24, 24):
        assert actual[i:i+24] == expected[i:i+24], (cases[i//24//256], i//24%256,
                                                    actual[i:i+24].hex(), expected[i:i+24].hex())
    print(cases[0][1], "vs guest FMUL/FADD:", count)


def verify(compiler):
    verify_dot(compiler)
    verify_matrix(compiler, False)
    verify_matrix(compiler, True)
