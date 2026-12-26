# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Cross-check SVE predicate reads using independent masks and original instructions."""
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
from typing import NamedTuple

import elf_cli as cli
from sve_length import ARCH, LENGTHS, PROFILE, WIDTHS
from sve_predicate import CPU_LENGTHS


class Case(NamedTuple):
    name: str
    asm: str
    word: int
    pg: int
    pn: int
    width: int
    rd: int  # -1 for a flag-only PTEST.


def fixtures(destinations=(0, 17, 31)):
    for pg in range(16):
        for pn in range(16):
            regs = (pg << 10) | (pn << 5)
            yield Case(f'test_{pg}_{pn}', f'ptest p{pg},p{pn}.b', 0x2550c000 | regs, pg, pn, 8, -1)
            for size, (suffix, width) in enumerate(zip('bhsd', WIDTHS, strict=True)):
                for rd in destinations:
                    dest = 'xzr' if rd == 31 else f'x{rd}'
                    word = 0x25208000 | (size << 22) | regs | rd
                    yield Case(f'count_{suffix}_{pg}_{pn}_{rd}', f'cntp {dest},p{pg},p{pn}.{suffix}',
                               word, pg, pn, width, rd)


EMPTY = bytes(max(LENGTHS) // 64)
FULL = bytes([255]) * len(EMPTY)
CUTS = bytes([0x91]) * len(EMPTY)
INPUTS = (
    (EMPTY, FULL), (FULL, EMPTY),
    (bytes([0x55]) * len(EMPTY), bytes([0xaa]) * len(EMPTY)),
    (CUTS, bytes([1]) + EMPTY[1:]),
    (CUTS, bytes([0x80]) * len(EMPTY)),
    (CUTS, bytes([0x10]) * len(EMPTY)),
    (bytes((37 * i + 217) % 256 for i in range(len(EMPTY))),
     bytes((103 * i + 113) % 256 for i in range(len(EMPTY)))),
)


def observation(bits, width, same, ptest, inputs):
    mask, operand = inputs
    mask = int.from_bytes(mask, 'little')
    operand = mask if same else int.from_bytes(operand, 'little')
    governed = [i for i in range(0, bits // 8, width // 8) if mask & (1 << i)]
    count = sum(bool(operand & (1 << i)) for i in governed)
    if not ptest:
        return count
    negative = bool(governed and (operand & (1 << governed[0])))
    carry = not governed or not (operand & (1 << governed[-1]))
    return 8 * negative + 4 * (count == 0) + 2 * carry


def proof_cases(big):
    guarded = ('str x30,[sp,#-16]!\nadr x8,.Lcallee\ncmp xzr,xzr\n{}\n'
               'csel x8,x8,x0,eq\nblr x8\nldr x30,[sp],#16\nret')
    code = (cli.function('leaf', '.Lcallee: ret')
            + cli.function('flags_kept', guarded.format('cntp x17,p8,p8.h'))
            + cli.function('flags_killed', guarded.format('ptest p0,p1.b'))
            + cli.function('target_killed', guarded.format('cntp x8,p8,p8.s'))
            + cli.function('protected', 'cntp x19,p15,p9.d\nret'))
    cli.assemble('proof', code, ARCH, big=big)
    cli.call('aarch64-linux-gnu-ld', '-EB' if big else '-EL', '-static', '-e', 'leaf', '-o', 'proof', 'proof.o')
    rows = cli.export('proof', 'proof-'+('be' if big else 'le'), 3, profile=PROFILE)
    assert {row['symbol'] for row in rows if 'source' in row} == {'leaf', 'flags_kept'}, rows
    assert {r['symbol']: r['refused'] for r in rows if 'refused' in r} == {
        'flags_killed': 'unproven_register_target', 'target_killed': 'unproven_register_target',
        'protected': 'preserved_register_modified'}, rows


def host_program(rows, cases, directory):
    code = r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "abcd/arm64/scalable_predicate.h"
struct RegisterState {
    const std::uint8_t (&inputs)[2][32];
    const unsigned vl, pg, pn;
    bool fault = false, bad_view = false;
    unsigned vl_reads = 0, reads = 0;
    std::uint64_t x0 = 7, x17 = 9;
    bool n = true, z = false, c = false, v = true;
    unsigned Flags() const { return n * 8 + z * 4 + c * 2 + v; }
    unsigned sve_vector_bits() {
        if (++vl_reads != 1 || reads) std::abort();
        if (fault) throw 42;
        return vl;
    }
    std::span<const std::uint8_t> read_sve_predicate(unsigned reg, unsigned bits) {
        if (fault || vl_reads != 1 || bits != vl ||
            reads >= (pg == pn ? 1u : 2u) || reg != (reads ? pn : pg)) std::abort();
        return {inputs[reads++], bits / 64 - unsigned(bad_view)};
    }
    void CheckUnchanged() const {
        if (x0 != 7 || x17 != 9 || Flags() != 9) std::abort();
    }
};
'''
    code += '\n'.join((cli.root/directory/row['source']).read_text() for row in rows)
    code += '\nstruct Probe { void (*run)(RegisterState&); unsigned pg, pn; bool discard; };\nconst Probe probes[] = {\n'
    code += ''.join(f'{{{row["id"]}, {case.pg}, {case.pn}, {int(case.rd == 31)}}},\n'
                    for row, case in zip(rows, cases, strict=True))
    code += '};\nconst std::uint8_t inputs[][2][32] = {\n'
    for pair in INPUTS:
        code += '{' + ','.join('{' + ','.join(map(str, data)) + '}' for data in pair) + '},\n'
    code += r'''};
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const unsigned bits = std::atoi(argv[1]);
    for (auto [run, pg, pn, discard] : probes) {
        for (const auto& input : inputs) {
            RegisterState normal{input, bits, pg, pn};
            run(normal);
            const std::uint64_t output[] = {normal.x0, normal.x17, normal.Flags()};
            if (normal.vl_reads != 1 || normal.reads != (discard ? 0u : pg == pn ? 1u : 2u) ||
                std::fwrite(output, sizeof output, 1, stdout) != 1) std::abort();
        }
        RegisterState fault{inputs[0], bits, pg, pn};
        fault.fault = true;
        try { run(fault); std::abort(); }
        catch (int error) {
            if (error != 42 || fault.vl_reads != 1 || fault.reads) std::abort();
            fault.CheckUnchanged();
        }
        if (!discard) {
            RegisterState short_view{inputs[0], bits, pg, pn};
            short_view.bad_view = true;
            try { run(short_view); std::abort(); }
            catch (const std::invalid_argument&) { short_view.CheckUnchanged(); }
        }
    }
}
'''
    return code


def guest_program(cases):
    code = ['.text', '.global _start', '_start:', 'adr x19,results', 'rdvl x0,#1',
            'str x0,[x19],#8', 'mov x23,#0x90000000']
    for case in cases:
        code.extend(('adr x20,inputs', f'mov x22,#{len(INPUTS)}', f'1: ldr p{case.pg},[x20]'))
        if case.pg != case.pn:
            code.extend(('add x24,x20,#32', f'ldr p{case.pn},[x24]'))
        code.extend(('mov x0,#7', 'mov x17,#9', 'msr nzcv,x23', f'bl {case.name}', 'mrs x3,nzcv',
                     'lsr x3,x3,#28', 'stp x0,x17,[x19],#16', 'str x3,[x19],#8', 'add x20,x20,#64',
                     'subs x22,x22,#1', 'b.ne 1b'))
    code.extend(('adr x1,results', 'sub x2,x19,x1', '1: mov x0,#1', 'mov x8,#64', 'svc #0',
                 'cmp x0,#0', 'b.le failed', 'add x1,x1,x0', 'subs x2,x2,x0', 'b.ne 1b',
                 'mov x0,#0', 'b exit', 'failed: mov x0,#1', 'exit: mov x8,#93', 'svc #0',
                 '.section .rodata', '.balign 2', 'inputs:'))
    code.extend('.byte ' + ','.join(map(str, data)) for pair in INPUTS for data in pair)
    code.extend(('.bss', '.balign 8', f'results: .skip {8 + 24 * len(cases) * len(INPUTS)}'))
    return '\n'.join(code) + '\n'


def check(compiler, big):
    order = 'be' if big else 'le'
    cases = list(fixtures())
    cli.assemble('reads', ''.join(cli.function(c.name, c.asm+'\nret') for c in cases), ARCH, big=big)
    cli.call('aarch64-linux-gnu-objcopy', '-O', 'binary', '-j', '.text', 'reads.o', 'reads.bin')
    assert list(struct.iter_unpack('<II', (cli.root/'reads.bin').read_bytes())) == [(c.word, 0xd65f03c0) for c in cases]
    disabled = cli.export('reads.o', 'off-'+order, 3)
    assert [row['symbol'] for row in disabled] == [c.name for c in cases]
    unexpected = [row for row in disabled if row['refused'] != 'requires_sve']
    assert not unexpected, unexpected[:4]
    directory = 'on-'+order
    rows = cli.export('reads.o', directory, profile=PROFILE)
    assert [row['symbol'] for row in rows] == [c.name for c in cases]
    assert not any('scalar_projection' in row for row in rows)
    proof_cases(big)

    (cli.root/'host.cc').write_text(host_program(rows, cases, directory))
    include = Path(__file__).resolve().parents[2]/'include'
    cli.call('ccache', compiler, '-std=c++20', '-I', include, '-c', 'host.cc', '-o', 'host.o')
    cli.call(compiler, 'host.o', '-o', 'host')
    cli.assemble('driver', guest_program(cases), ARCH, big=big)
    cli.call('aarch64-linux-gnu-ld', '-EB' if big else '-EL', '-static', '-o', 'guest', 'driver.o', 'reads.o')

    emulator = 'qemu-aarch64_be' if big else 'qemu-aarch64'
    native = '<' if sys.byteorder == 'little' else '>'
    target = '>' if big else '<'
    hosts = {bits: subprocess.check_output(['./host', str(bits)], cwd=cli.root) for bits in LENGTHS}
    for model, lengths in CPU_LENGTHS.items():
        for bits in lengths:
            cpu = f'max,sve-default-vector-length={bits//8}' if model == 'max' else model
            guest = subprocess.check_output([emulator, '-cpu', cpu, 'guest'], cwd=cli.root)
            assert int.from_bytes(guest[:8], 'big' if big else 'little') * 8 == bits, (order, cpu)
            actual = struct.iter_unpack(target+'QQQ', guest[8:])
            recovered = struct.iter_unpack(native+'QQQ', hosts[bits])
            values = {(width, same, flags, i): observation(bits, width, same, flags, data)
                      for width in WIDTHS for same in (False, True) for flags in (False, True)
                      for i, data in enumerate(INPUTS)}
            for (case, i), a, b in zip(((c, i) for c in cases for i in range(len(INPUTS))), actual, recovered, strict=True):
                value = values[case.width, case.pg == case.pn, case.rd < 0, i]
                expected = (value if case.rd == 0 else 7, value if case.rd == 17 else 9,
                            value if case.rd < 0 else 9)
                assert a == b == expected, (order, cpu, case, INPUTS[i], a, b, expected)
    if 'ABCD_ARM64_EVIDENCE' in os.environ:
        version = cli.call(emulator, '--version').splitlines()[0]
        input_bytes = b''.join(data for pair in INPUTS for data in pair)
        identity = {c.word: hashlib.sha256(c.asm.encode('ascii')+b'\nret\n'+input_bytes).hexdigest() for c in cases}
        cli.write_evidence('sve_predicate_reads', order, [dict(word=c.word, probe=f'{c.name}:{cpu}', case_id=identity[c.word],
            executions=len(lengths)*len(INPUTS), byte_order=order, oracle='qemu', disabled='requires_sve',
            runtime=dict(environment='linux-user', version=version, cpus=[cpu], vector_bits=list(lengths),
                         predicate_pairs=len(INPUTS)))
            for cpu, lengths in CPU_LENGTHS.items() for c in cases])
    print(order, len(cases), 'readers x', len(INPUTS), 'input pairs per CPU/length in', CPU_LENGTHS)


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
