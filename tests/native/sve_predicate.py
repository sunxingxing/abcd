# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Compare predicate initializers against real SVE and a separate lane model."""
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

import elf_cli as cli
from sve_length import ARCH, LENGTHS, PROFILE, WIDTHS

CPU_LENGTHS = {'max': LENGTHS, 'a64fx': (512,), 'neoverse-v1': (256,), 'neoverse-n2': (128,)}


def fixtures():
    for opcode, mnemonic, flags in ((0x2518e000, 'ptrue', False), (0x2519e000, 'ptrues', True)):
        for size, (suffix, width) in enumerate(zip('bhsd', WIDTHS, strict=True)):
            for pattern in range(32):
                for reg in range(16):
                    word = opcode | size << 22 | pattern << 5 | reg
                    yield (f'{mnemonic}_{suffix}_{pattern}_{reg}', f'{mnemonic} p{reg}.{suffix},#{pattern}',
                           word, reg, width, pattern, flags)
    for reg in range(16):
        yield f'pfalse_{reg}', f'pfalse p{reg}.b', 0x2518e400 | reg, reg, 0, 0, False


def reference(bits, width, pattern):
    if not width:
        return bytes(bits // 64)
    lanes = bits // width
    exact = (0, *range(1, 9), 16, 32, 64, 128, 256)
    if pattern == 0:
        count = 1 << (lanes.bit_length() - 1)
    elif pattern < len(exact):
        count = exact[pattern] if exact[pattern] <= lanes else 0
    elif pattern in (29, 30):
        count = lanes - lanes % (33 - pattern)
    else:
        count = lanes if pattern == 31 else 0
    return sum(1 << (i * (width // 8)) for i in range(count)).to_bytes(bits // 64, 'little')


def check(compiler, big):
    order = 'be' if big else 'le'
    cases = list(fixtures())
    cli.assemble('predicates', ''.join(cli.function(name, asm + '\nret') for name, asm, *_ in cases), ARCH, big=big)
    cli.call('aarch64-linux-gnu-objcopy', '-O', 'binary', '-j', '.text', 'predicates.o', 'predicates.bin')
    words = list(struct.iter_unpack('<II', (cli.root/'predicates.bin').read_bytes()))
    assert words == [(word, 0xd65f03c0) for _, _, word, *_ in cases]
    disabled = cli.export('predicates.o', 'off-'+order, 3)
    assert [row['symbol'] for row in disabled] == [case[0] for case in cases]
    unexpected = [row for row in disabled if row['refused'] != 'requires_sve']
    assert not unexpected, unexpected[:4]
    directory = 'on-'+order
    rows = cli.export('predicates.o', directory, profile=PROFILE)
    assert [row['symbol'] for row in rows] == [case[0] for case in cases]
    assert not any('scalar_projection' in row for row in rows)

    # A live GPR and a live fixed vector half can share a number with Pd.
    # Neither should lose the address proof across the predicate write.
    proof = cli.function('gpr_target', 'adr x8,1f\nptrue p8.b\nbr x8\n1: ret')
    proof += cli.function('leaf', '.Lleaf: ret')
    proof += cli.function('vector_target', 'str x30,[sp,#-16]!\nadr x8,.Lleaf\nfmov d0,x8\n'
                          'pfalse p0.b\nfmov x9,d0\nblr x9\nldr x30,[sp],#16\nret')
    # EQ selects a proven callee only if the old flags still hold.
    guarded = ('str x30,[sp,#-16]!\nadr x8,.Lleaf\ncmp xzr,xzr\n{} p0.s,vl64\n'
               'csel x8,x8,x0,eq\nblr x8\nldr x30,[sp],#16\nret')
    proof += cli.function('keep_flags', guarded.format('ptrue'))
    proof += cli.function('replace_flags', guarded.format('ptrues'))
    cli.assemble('proof', proof, ARCH, big=big)
    # The existing vector transfer proof carries a fixed VA, not an ET_REL base.
    cli.call('aarch64-linux-gnu-ld', '-EB' if big else '-EL', '-static', '-e', 'gpr_target',
             '-o', 'proof', 'proof.o')
    proven = cli.export('proof', 'proof-'+order, 3, profile=PROFILE)
    assert {row['symbol'] for row in proven if 'source' in row} == {
        'gpr_target', 'vector_target', 'leaf', 'keep_flags'}
    assert {row['symbol']: row['refused'] for row in proven if 'refused' in row} == {
        'replace_flags': 'unproven_register_target'}

    program = r'''
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <span>
#include "abcd/arm64/scalable_predicate.h"

struct RegisterState {
    unsigned vl;
    bool fault = false;
    unsigned reads = 0;
    unsigned written = 16;
    bool n, z, c, v;
    std::array<std::array<std::uint8_t, 32>, 16> predicates;
    RegisterState(unsigned bits, unsigned flags)
        : vl(bits), n(flags & 8), z(flags & 4), c(flags & 2), v(flags & 1) {
        for (auto& p : predicates) p.fill(0xa5);
    }
    unsigned Flags() const { return n * 8 + z * 4 + c * 2 + v; }
    unsigned sve_vector_bits() {
        if (++reads != 1 || written != 16) std::abort();
        if (fault) throw 42;
        return vl;
    }
    void write_sve_predicate(unsigned reg, const abcd::arm64::ScalablePredicate& value) {
        if (reg >= predicates.size() || written != 16 || reads != 1 || fault)
            std::abort();
        const auto bytes = value.Bytes();
        if (bytes.size() != vl / 64) std::abort();
        written = reg;
        std::copy(bytes.begin(), bytes.end(), predicates[reg].begin());
    }
    void CheckOtherRegisters(unsigned reg) const {
        for (unsigned i = 0; i < predicates.size(); ++i)
            if (i != reg && !std::ranges::all_of(predicates[i], [](auto b) { return b == 0xa5; }))
                std::abort();
    }
};
'''
    program += '\n'.join((cli.root/directory/row['source']).read_text() for row in rows)
    program += '\nstruct Probe { void (*run)(RegisterState&); unsigned reg; };\nconst Probe probes[] = {\n'
    program += ''.join(f'{{{row["id"]}, {case[3]}}},\n' for row, case in zip(rows, cases, strict=True))
    program += r'''};
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const unsigned bits = std::atoi(argv[1]);
    for (auto [run, reg] : probes) {
        RegisterState normal(bits, reg);
        run(normal);
        normal.CheckOtherRegisters(reg);
        if (normal.written != reg || normal.reads != 1 ||
            std::fwrite(normal.predicates[reg].data(), bits / 64, 1, stdout) != 1 ||
            std::fputc(normal.Flags(), stdout) == EOF || std::fputc(0, stdout) == EOF)
            std::abort();
        RegisterState fault(bits, reg);
        fault.fault = true;
        try { run(fault); std::abort(); }
        catch (int error) {
            fault.CheckOtherRegisters(16);
            if (error != 42 || fault.written != 16 || fault.reads != 1 || fault.Flags() != reg)
                std::abort();
        }
    }
}
'''
    (cli.root/'host.cc').write_text(program)
    include = Path(__file__).resolve().parents[2]/'include'
    cli.call('ccache', compiler, '-std=c++20', '-I', include, '-c', 'host.cc', '-o', 'host.o')
    cli.call(compiler, 'host.o', '-o', 'host')

    assembly = ['.text', '.global _start', '_start:', 'adr x19,buffer', 'adr x20,initial',
                'rdvl x0,#1', 'str x0,[x19],#8']
    for name, _, _, reg, *_ in cases:
        # Keep STR P aligned. The second byte after each predicate is padding.
        assembly.extend((f'ldr p{reg},[x20]', f'mov x21,#{reg << 28}', 'msr nzcv,x21', f'bl {name}',
                         'mrs x3,nzcv', 'lsr x3,x3,#28', f'str p{reg},[x19]', 'addpl x19,x19,#1',
                         'strb w3,[x19],#2'))
    assembly.extend(('adr x1,buffer', 'sub x2,x19,x1', '1: mov x0,#1', 'mov x8,#64', 'svc #0',
                     'cmp x0,#0', 'b.le failed', 'add x1,x1,x0', 'subs x2,x2,x0', 'b.ne 1b',
                     'mov x0,#0', 'b exit', 'failed: mov x0,#1', 'exit: mov x8,#93', 'svc #0',
                     '.section .rodata', 'initial: .fill 32,1,0xa5', '.bss', '.balign 8',
                     f'buffer: .skip {8 + len(cases) * (max(LENGTHS) // 64 + 2)}'))
    cli.assemble('driver', '\n'.join(assembly) + '\n', ARCH, big=big)
    cli.call('aarch64-linux-gnu-ld', '-EB' if big else '-EL', '-static', '-o', 'guest', 'driver.o', 'predicates.o')
    emulator = 'qemu-aarch64_be' if big else 'qemu-aarch64'
    hosts = {bits: subprocess.check_output(['./host', str(bits)], cwd=cli.root) for bits in LENGTHS}
    for model, lengths in CPU_LENGTHS.items():
        for bits in lengths:
            cpu = f'max,sve-default-vector-length={bits//8}' if model == 'max' else model
            guest = subprocess.check_output([emulator, '-cpu', cpu, 'guest'], cwd=cli.root)
            assert int.from_bytes(guest[:8], 'big' if big else 'little') * 8 == bits, (order, cpu, guest[:8])
            host = hosts[bits]
            size = bits // 64 + 2
            assert len(guest) - 8 == len(host) == size * len(cases)
            for i, case in enumerate(cases):
                start, end = i * size, (i + 1) * size
                actual, recovered = guest[8+start:8+end], host[start:end]
                _, _, _, reg, width, pattern, write_flags = case
                predicate = reference(bits, width, pattern)
                # PredTest uses the result itself as its mask: empty yields Z+C,
                # nonempty yields N. Non-flag writers retain the original nibble.
                flags = (8 if any(predicate) else 6) if write_flags else reg
                expected = predicate + bytes((flags, 0))
                assert actual == recovered == expected, (order, cpu, case, actual.hex(), recovered.hex(), expected.hex())
    if 'ABCD_ARM64_EVIDENCE' in os.environ:
        version = cli.call(emulator, '--version').splitlines()[0]
        cli.write_evidence('sve_predicate', order, [dict(word=word, probe=name if cpu == 'max' else f'{name}:{cpu}',
            executions=len(lengths), byte_order=order, oracle='qemu', disabled='requires_sve',
            runtime=dict(environment='linux-user', version=version, cpus=[cpu], vector_bits=list(lengths)))
            for cpu, lengths in CPU_LENGTHS.items() for name, _, word, *_ in cases])
    print(order, len(cases), 'predicate initializers per CPU/length in', CPU_LENGTHS)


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
