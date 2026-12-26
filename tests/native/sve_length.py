# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Check SVE scalar length queries against model and original instructions."""
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

import elf_cli as cli

WIDTHS = (8, 16, 32, 64)
LENGTHS = tuple(range(128, 2049, 128))
PROFILE = 'arm64+sve'
ARCH = 'armv8.2-a+sve'


def fixtures():
    for size, (suffix, width) in enumerate(zip('bhwd', WIDTHS, strict=True)):
        for pattern in range(32):
            for scale in range(1, 17):
                word = 0x0420e000 | (size << 22) | ((scale - 1) << 16) | (pattern << 5)
                yield f'length_{suffix}_{pattern}_{scale}', f'cnt{suffix} x0, #{pattern}, mul #{scale}', word, width, pattern, scale
    yield 'length_discard', 'cntb xzr', 0x0420e3ff, 8, 31, 1
    for scale in range(-32, 32):
        yield f'length_bytes_{scale + 32}', f'rdvl x0, #{scale}', 0x04bf5000 | ((scale & 63) << 5), 8, 31, scale
    yield 'length_bytes_discard', 'rdvl xzr, #0', 0x04bf501f, 8, 31, 0
    for opcode, family, width in ((0x04205000, 'addvl', 8), (0x04605000, 'addpl', 64)):
        for reg, base in ((0, 'x0'), (1, 'x1'), (31, 'sp')):
            for scale in range(-32, 32):
                word = opcode | (reg << 16) | ((scale & 63) << 5)
                yield f'address_{family}_{reg}_{scale + 32}', f'{family} x0,{base},#{scale}', word, width, 31, scale
    for size, (suffix, width) in enumerate(zip('bhwd', WIDTHS, strict=True)):
        for operation, direction, opcode in (('inc', 1, 0x0430e000), ('dec', -1, 0x0430e400)):
            for pattern in range(32):
                for scale in range(1, 17):
                    word = opcode | (size << 22) | ((scale - 1) << 16) | (pattern << 5)
                    inst = f'{operation}{suffix} x0,#{pattern},mul #{scale}'
                    yield f'lane_{operation}_{suffix}_{pattern}_{scale}', inst, word, width, pattern, direction * scale
    yield 'lane_inc_discard', 'incb xzr', 0x0430e3ff, 8, 31, 1
    yield 'lane_dec_discard', 'decd xzr', 0x04f0e7ff, 64, 31, -1


def expected(bits, sp, name, width, pattern, scale, word):
    if word & 31 == 31:
        return 7
    lanes = bits // width
    if pattern == 0:
        count = 1 << (lanes.bit_length() - 1)
    elif pattern < 14:
        wanted = pattern if pattern <= 8 else 1 << (pattern - 5)
        count = wanted if wanted <= lanes else 0
    elif pattern in (29, 30):
        unit = 4 if pattern == 29 else 3
        count = (lanes // unit) * unit
    else:
        count = lanes if pattern == 31 else 0
    base = 7 if name.startswith('lane_') else 0
    if name.startswith('address_'):
        base = {0: 7, 1: -16, 31: sp}[(word >> 16) & 31]
    return (base + count * scale) & ((1 << 64) - 1)


def check(compiler, big):
    order = 'be' if big else 'le'
    endian = '>' if big else '<'
    cases = list(fixtures())
    cli.assemble('sve', ''.join(cli.function(name, asm + '\nret') for name, asm, *_ in cases), ARCH, big=big)
    cli.call('aarch64-linux-gnu-objcopy', '-O', 'binary', '-j', '.text', 'sve.o', 'sve.bin')
    pairs = list(struct.iter_unpack('<II', (cli.root/'sve.bin').read_bytes()))
    assert pairs == [(word, 0xd65f03c0) for _, _, word, *_ in cases]
    disabled = cli.export('sve.o', 'off-'+order, 3)
    assert len(disabled) == len(cases) and all(row['refused'] == 'requires_sve' for row in disabled)
    directory = 'on-'+order
    rows = cli.export('sve.o', directory, profile=PROFILE)
    assert [row['symbol'] for row in rows] == [case[0] for case in cases]
    assert not any('scalar_projection' in row for row in rows)
    proof_cases = (
        ('adr x8, 1f\ncntb x8\nbr x8\n1: ret', 'unproven_register_target'),
        ('cntb x19\nret', 'preserved_register_modified'),
        ('adr x8, 1f\naddvl x8,x8,#1\nbr x8\n1: ret', 'unproven_register_target'),
        ('addpl x19,x1,#1\nret', 'preserved_register_modified'),
        ('addvl sp,sp,#-1\naddvl sp,sp,#1\nret', 'unproven_scalable_stack'),
        ('addpl sp,sp,#0\nret', 'unproven_scalable_stack'),
    )
    cli.assemble('proof', ''.join(cli.function(f'proof_{i}', asm)
                                  for i, (asm, _) in enumerate(proof_cases)), ARCH, big=big)
    proofs = cli.export('proof.o', 'refused-'+order, 3, profile=PROFILE)
    assert {r['symbol']:r['refused'] for r in proofs} == {
        f'proof_{i}':reason for i, (_, reason) in enumerate(proof_cases)}, proofs

    code = r'''
#include <cstdio>
#include <cstdlib>
#include "abcd/arm64/scalable_vector_length.h"
using u64 = unsigned long long;
struct RegisterState {
    u64 x0 = 7, x1 = ~15ull, sp = 0;
    unsigned vl, reads = 0;
    bool fault = false;
    unsigned sve_vector_bits() {
        if (++reads != 1) std::abort();
        if (fault) throw 42;
        return vl;
    }
};
'''
    for row in rows:
        code += (cli.root/directory/row['source']).read_text() + '\n'
    code += 'using Test = void(*)(RegisterState&);\nconst Test cases[] = {'
    code += ','.join(row['id'] for row in rows)
    code += r'''};
int main(int argc, char** argv) {
    if (argc != 3) return 2;
    const auto bits = static_cast<unsigned>(std::atoi(argv[1]));
    const auto stack = std::strtoull(argv[2], nullptr, 10);
    for (auto run : cases) {
        RegisterState normal{.sp = stack, .vl = bits};
        run(normal);
        if (normal.reads != 1 || normal.sp != stack || normal.x1 != ~15ull ||
            std::fwrite(&normal.x0, sizeof(normal.x0), 1, stdout) != 1)
            std::abort();
        RegisterState fault{.sp = stack, .vl = bits, .fault = true};
        try { run(fault); std::abort(); }
        catch (int error) {
            if (error != 42 || fault.x0 != 7 || fault.x1 != ~15ull || fault.sp != stack || fault.reads != 1)
                std::abort();
        }
    }
}
'''
    (cli.root/'sve.cc').write_text(code)
    include = Path(__file__).resolve().parents[2]/'include'
    cli.call('ccache', compiler, '-std=c++20', '-I', include, '-c', 'sve.cc', '-o', 'host.o')
    cli.call(compiler, 'host.o', '-o', 'host')

    size = 8 * (2 + len(cases))
    body = ('.text\n.global _start\n_start:\nadr x19,buffer\nrdvl x0,#1\nstr x0,[x19],#8\n'
            'mov x0,sp\nstr x0,[x19],#8\n')
    for name, *_ in cases:
        body += f'mov x0,#7\nmov x1,#-16\nbl {name}\nstr x0,[x19],#8\n'
    body += f'adr x1,buffer\nmov x0,#1\nmov x2,#{size}\nmov x8,#64\nsvc #0\nmov x0,#0\nmov x8,#93\nsvc #0\n.bss\n.balign 8\nbuffer: .skip {size}\n'
    cli.assemble('driver', body, ARCH, big=big)
    cli.call('aarch64-linux-gnu-ld', '-EB' if big else '-EL', '-static', '-o', 'guest', 'driver.o', 'sve.o')
    emulator = 'qemu-aarch64_be' if big else 'qemu-aarch64'
    for bits in LENGTHS:
        cpu = f'max,sve-default-vector-length={bits//8}'
        actual = subprocess.check_output([emulator, '-cpu', cpu, 'guest'], cwd=cli.root)
        vl_bytes, sp, *observed = [n for (n,) in struct.iter_unpack(endian+'Q', actual)]
        assert vl_bytes * 8 == bits, (order, cpu, vl_bytes)
        reference = [expected(bits, sp, name, w, p, s, word) for name, _, word, w, p, s in cases]
        emitted = subprocess.check_output(['./host', str(bits), str(sp)], cwd=cli.root)
        native_endian = '<' if sys.byteorder == 'little' else '>'
        host = [n for (n,) in struct.iter_unpack(native_endian+'Q', emitted)]
        for case, a, b, c in zip(cases, observed, host, reference, strict=True):
            assert a == b == c, (case, bits, order, a, b, c)
    if 'ABCD_ARM64_EVIDENCE' in os.environ:
        version = cli.call(emulator, '--version').splitlines()[0]
        cli.write_evidence('sve_count', order, [dict(word=word, probe=name,
            executions=len(LENGTHS), byte_order=order, oracle='qemu', disabled='requires_sve',
            runtime=dict(environment='linux-user', version=version, cpus=['max'],
                         vector_bits=list(LENGTHS))) for name, _, word, *_ in cases])
    print(order, len(cases), 'length queries at vector sizes', LENGTHS)


if __name__ == '__main__':
    for tool in ('ccache', 'aarch64-linux-gnu-gcc', 'aarch64-linux-gnu-ld', 'aarch64-linux-gnu-objcopy',
                 'qemu-aarch64', 'qemu-aarch64_be'):
        if not shutil.which(tool):
            print('missing:', tool)
            sys.exit(77)
    cli.cli = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as folder:
        cli.root = Path(folder)
        for big in (False, True):
            check(sys.argv[2], big)
