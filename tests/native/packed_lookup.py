# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Compare packed lookups to independently expanded byte indices on ARM64."""
from pathlib import Path
import random
import subprocess

import elf_cli as cli


def forms():
    # Index width, element bytes, encoding of part zero, distance between parts.
    for bits, size, base, step in ((2, 1, 0x4e801000, 0x2000),
                                   (2, 2, 0x4ec00000, 0x1000),
                                   (4, 1, 0x4e402000, 0x4000),
                                   (4, 2, 0x4e401000, 0x2000)):
        shape = "16b" if size == 1 else "8h"
        for part in range(size*8//bits):
            for dst, table, indices in ((0,1,2), (1,1,2), (2,1,2), (0,31,31)):
                word = base + part*step + (indices << 16) + (table << 5) + dst
                registers = f"v{table}.{shape}"
                if bits == 4 and size == 2:
                    registers += f",v{(table+1)%32}.{shape}"
                asm = f"luti{bits} v{dst}.{shape},{{{registers}}},v{indices}[{part}]"
                yield word, asm, bits, size, part, dst, table, indices


def verify(compiler):
    cases = list(forms())
    cli.check_assembler(cases, "armv9.5-a+lut")
    cli.assemble("lookup", "".join(cli.function(f"lookup{i}", f".inst {word:#x}\nret")
                                     for i, (word, *_) in enumerate(cases)))
    off = cli.export("lookup.o", "lookup-off", 3, profile="arm64+i8mm+dotprod")
    assert len(off) == len(cases) and all(r.get("refused") == "requires_lut" for r in off)
    rows = cli.export("lookup.o", "lookup-on", profile="arm64+lut")
    assert [r["symbol"] for r in rows] == [f"lookup{i}" for i in range(len(cases))]
    cli.assemble("lookup_saved", cli.function("dirty", ".inst 0x4e821028\nret"))
    [dirty] = cli.export("lookup_saved.o", "lookup-saved", 3, profile="arm64+lut")
    assert dirty["refused"] == "preserved_register_modified"

    code = """
#include <array>
#include <cassert>
#include <cstdio>
#include "abcd/native/vector.h"
struct RegisterState {
  std::array<std::array<unsigned long long,2>,32> vectors{};
};
"""
    code += "\n".join((cli.root/"lookup-on"/r["source"]).read_text() for r in rows)
    code += """
void run(void (*fn)(RegisterState&), unsigned dst, unsigned count) {
  while (count--) {
    RegisterState s;
    for (unsigned i : {0u,1u,2u,31u})
      assert(std::fread(&s.vectors[i],16,1,stdin)==1);
    auto prior=s.vectors;
    fn(s);
    prior[dst]=s.vectors[dst];
    assert(prior==s.vectors);
    std::fwrite(&s.vectors[dst],16,1,stdout);
  }
}
int main() {
"""
    rng = random.Random(571)
    samples = 80
    inputs, guest = bytearray(), bytearray()
    for row, (_, _, bits, size, part, dst, table, indices) in zip(rows, cases):
        code += f"run({row['id']},{dst},{samples});\n"
        for n in range(samples):
            state = {i: rng.getrandbits(128).to_bytes(16,"little") for i in (0,1,2,31)}
            if n < 16:
                state[indices] = bytes([n*17])*16
            inputs.extend(b"".join(state.values()))
            # Expand each packed selector to the byte positions consumed by TBL.
            selectors = int.from_bytes(state[indices], "little") >> (part*bits*16//size)
            guest.extend(state[table])
            guest.extend(state[(table+1)%32])
            for _ in range(16//size):
                offset = (selectors % (1 << bits))*size
                guest.extend(range(offset, offset+size))
                selectors >>= bits
    count = samples*len(cases)
    (cli.root/"lookup.bin").write_bytes(guest)
    cli.assemble("lookup_ref", f"""
.global _start
_start:
    adr x1, inputs
    adr x2, results
    ldr x3, ={count}
1:  ld1 {{v0.16b,v1.16b,v2.16b}},[x1],#48
    tbl v3.16b,{{v0.16b,v1.16b}},v2.16b
    str q3,[x2],#16
    subs x3,x3,#1
    b.ne 1b
    mov x0,#1
    adr x1,results
    ldr x2, ={count*16}
    mov x8,#64
    svc #0
    mov x0,#0
    mov x8,#93
    svc #0
    .ltorg
    .balign 16
inputs: .incbin "lookup.bin"
    .bss
    .balign 16
results: .skip {count*16}
""")
    cli.call("aarch64-linux-gnu-ld","-static","lookup_ref.o","-o","lookup_ref")
    expected = subprocess.check_output(["qemu-aarch64","-cpu","max","lookup_ref"],cwd=cli.root)
    (cli.root/"lookup.cc").write_text(code+"}\n")
    include = Path(__file__).resolve().parents[2]/"include"
    cli.call("ccache",compiler,"-std=c++20","-O2","-I",str(include),"-c","lookup.cc","-o","lookup_host.o")
    cli.call(compiler,"lookup_host.o","-o","lookup_host")
    actual = subprocess.check_output([cli.root/"lookup_host"],cwd=cli.root,input=inputs)
    assert len(actual) == len(expected) == count*16
    for i in range(count):
        assert actual[i*16:i*16+16] == expected[i*16:i*16+16], (cases[i//samples],i%samples)
    cli.record_differential("lookup.o",rows,off,samples,oracle="qemu_sequence")
    print("Packed lookup against expanded TBL:", count)
