# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Shared QEMU fixture for a checked predicate writeback with borrowed inputs."""
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

import elf_cli as cli
from sve_length import ARCH, LENGTHS, PROFILE
from sve_predicate import CPU_LENGTHS


ACTIVE_MAX = max(LENGTHS) // 64


def partitions(count):
    if not count:
        yield ()
    else:
        for prefix in partitions(count - 1):
            for label in range(max(prefix, default=-1) + 2):
                yield (*prefix, label)


def host_program(rows, cases, directory, inputs, roles):
    code = r'''
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "abcd/arm64/scalable_predicate.h"
constexpr unsigned Roles = ROLE_COUNT;
struct RegisterState {
    using Bytes = std::array<std::uint8_t, 32>;
    using Bank = std::array<Bytes, 16>;
    const unsigned vl, pd;
    unsigned lengths = 0, reads = 0, writes = 0, count = 0, short_read = Roles - 1;
    std::array<unsigned, Roles - 1> read_order{};
    Bank bank;
    bool fault = false, n = true, z = false, c = false, v = true;
    RegisterState(unsigned bits, const std::array<unsigned, Roles>& roles, const std::uint8_t (&input)[Roles][32])
        : vl(bits), pd(roles.back()) {
        for (auto& p : bank) p.fill(0x67);
        unsigned seen = 0;
        for (unsigned i = 0; i < roles.size(); ++i) {
            unsigned reg = roles[i], bit = 1u << reg;
            if (seen & bit) continue;
            seen |= bit;
            if (i+1 < Roles) read_order[count++] = reg;
            std::copy_n(input[i], sizeof input[i], bank[reg].begin());
        }
    }
    unsigned Flags() const { return n*8 + z*4 + c*2 + v; }
    unsigned sve_vector_bits() {
        if (++lengths != 1 || reads || writes) std::abort();
        if (fault) throw 42;
        return vl;
    }
    std::span<const std::uint8_t> read_sve_predicate(unsigned reg, unsigned bits) {
        if (fault || lengths != 1 || bits != vl || writes ||
            reads >= count || reg != read_order[reads]) std::abort();
        const unsigned size = bits / 64 - unsigned(reads++ == short_read);
        return {bank[reg].data(), size};
    }
    void write_sve_predicate(unsigned reg, const abcd::arm64::ScalablePredicate& value) {
        if (fault || lengths != 1 || writes++ || reads != count || reg != pd) std::abort();
        const auto bytes = value.Bytes();
        if (bytes.size() != vl/64) std::abort();
        std::copy(bytes.begin(), bytes.end(), bank[pd].begin());
    }
};
'''
    code += '\n'.join((cli.root/directory/row['source']).read_text() for row in rows)
    code += '\nstruct Probe { void (*run)(RegisterState&); std::array<unsigned,Roles> roles; };\nconst Probe probes[] = {\n'
    code += ''.join(f'{{{row["id"]}, {{{",".join(map(str,case.regs))}}}}},\n'
                    for row, case in zip(rows, cases, strict=True))
    code += '};\nconst std::uint8_t inputs[][Roles][32] = {\n'
    for group in inputs:
        code += '{' + ','.join('{' + ','.join(map(str, data)) + '}' for data in group) + '},\n'
    code += r'''};
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const unsigned bits = std::atoi(argv[1]);
    for (const auto& [run, roles] : probes) {
        for (const auto& input : inputs) {
            RegisterState normal(bits, roles, input);
            const auto before = normal.bank;
            run(normal);
            for (unsigned reg = 0; reg < normal.bank.size(); ++reg) {
                const unsigned offset = reg == normal.pd ? bits/64 : 0;
                if (!std::equal(normal.bank[reg].begin()+offset, normal.bank[reg].end(),
                                before[reg].begin()+offset)) std::abort();
            }
            if (normal.lengths != 1 || normal.writes != 1 || normal.reads != normal.count ||
                std::fwrite(normal.bank[normal.pd].data(), bits/64, 1, stdout) != 1 ||
                std::fputc(normal.Flags(), stdout) == EOF || std::fputc(0, stdout) == EOF) std::abort();
        }
        RegisterState fault(bits, roles, inputs[0]);
        const auto before = fault.bank;
        fault.fault = true;
        try { run(fault); std::abort(); }
        catch (int error) {
            if (error != 42 || fault.lengths != 1 || fault.reads || fault.writes || fault.Flags() != 9 ||
                fault.bank != before) std::abort();
        }
        RegisterState bad(bits, roles, inputs[0]);
        bad.short_read = bad.count - 1;
        try { run(bad); std::abort(); }
        catch (const std::invalid_argument&) {
            if (bad.writes || bad.Flags() != 9 || bad.bank != before) std::abort();
        }
    }
}
'''
    return code.replace("ROLE_COUNT", str(roles))


def guest_program(cases, inputs, roles):
    code = ['.text', '.global _start', '_start:', 'adr x19,results', 'rdvl x0,#1',
            'str x0,[x19],#8', 'mov x23,#0x90000000']
    for case in cases:
        code.extend(('adr x20,inputs', f'mov x22,#{len(inputs)}', '1:'))
        loaded = set()
        for i, reg in enumerate(case.regs):
            if reg not in loaded:
                code.extend((f'add x24,x20,#{ACTIVE_MAX*i}', f'ldr p{reg},[x24]'))
                loaded.add(reg)
        code.extend(('msr nzcv,x23', f'bl {case.name}', 'mrs x3,nzcv', 'lsr x3,x3,#28',
                     f'str p{case.regs[-1]},[x19]', 'addpl x19,x19,#1', 'strb w3,[x19],#2',
                     f'add x20,x20,#{roles*ACTIVE_MAX}', 'subs x22,x22,#1', 'b.ne 1b'))
    code.extend(('adr x1,results', 'sub x2,x19,x1', '1: mov x0,#1', 'mov x8,#64', 'svc #0',
                 'cmp x0,#0', 'b.le failed', 'add x1,x1,x0', 'subs x2,x2,x0', 'b.ne 1b',
                 'mov x0,#0', 'b exit', 'failed: mov x0,#1', 'exit: mov x8,#93', 'svc #0',
                 '.section .rodata', '.balign 2', 'inputs:'))
    code.extend('.byte ' + ','.join(map(str, data)) for group in inputs for data in group)
    size = 8 + len(cases) * len(inputs) * (ACTIVE_MAX+2)
    code.extend(('.bss', '.balign 8', f'results: .skip {size}'))
    return '\n'.join(code) + '\n'


def check_writes(compiler, big, cases, inputs, reference, semantic_key, *, evidence,
                 proof=None, oracle_control=None):
    order = 'be' if big else 'le'
    assert cases and inputs and len({c.word for c in cases}) == len(cases)
    roles = len(cases[0].regs)
    assert all(len(c.regs) == roles for c in cases)
    assert all(len(group) == roles and all(len(value) == ACTIVE_MAX for value in group) for group in inputs)
    cli.assemble('predicate', ''.join(cli.function(c.name, c.asm+'\nret') for c in cases), ARCH, big=big)
    cli.call('aarch64-linux-gnu-objcopy', '-O', 'binary', '-j', '.text', 'predicate.o', 'predicate.bin')
    assert list(struct.iter_unpack('<II', (cli.root/'predicate.bin').read_bytes())) == [(c.word, 0xd65f03c0) for c in cases]
    disabled = cli.export('predicate.o', 'off-'+order, 3)
    assert [row['symbol'] for row in disabled] == [c.name for c in cases]
    unexpected = [row for row in disabled if row['refused'] != 'requires_sve']
    assert not unexpected, unexpected[:4]
    directory = 'on-'+order
    rows = cli.export('predicate.o', directory, profile=PROFILE)
    assert [row['symbol'] for row in rows] == [c.name for c in cases]
    assert not any('scalar_projection' in row for row in rows)
    if proof is not None:
        proof(big)

    (cli.root/'host.cc').write_text(host_program(rows, cases, directory, inputs, roles))
    include = Path(__file__).resolve().parents[2]/'include'
    cli.call('ccache', compiler, '-std=c++20', '-I', include, '-c', 'host.cc', '-o', 'host.o')
    cli.call(compiler, 'host.o', '-o', 'host')
    cli.assemble('driver', guest_program(cases, inputs, roles), ARCH, big=big)
    cli.call('aarch64-linux-gnu-ld', '-EB' if big else '-EL', '-static', '-o', 'guest', 'driver.o', 'predicate.o')

    alternate_oracle = oracle_control(big, cases) if oracle_control else None
    emulator = 'qemu-aarch64_be' if big else 'qemu-aarch64'
    hosts = {bits: subprocess.check_output(['./host', str(bits)], cwd=cli.root) for bits in LENGTHS}
    oracle_limited = {}
    mismatches = 0
    for model, lengths in CPU_LENGTHS.items():
        for bits in lengths:
            cpu = f'max,sve-default-vector-length={bits//8}' if model == 'max' else model
            guest = subprocess.check_output([emulator, '-cpu', cpu, 'guest'], cwd=cli.root)
            assert int.from_bytes(guest[:8], 'big' if big else 'little') * 8 == bits, (order, cpu)
            guest = guest[8:]
            host = hosts[bits]
            size = bits // 64 + 2
            assert len(guest) == len(host) == size * len(cases) * len(inputs)
            expected = {}
            limited, alternate = alternate_oracle(emulator, cpu, model, bits) if alternate_oracle else (set(), b'')
            if limited:
                assert len(alternate) == len(guest)
            for key in limited:
                oracle_limited.setdefault((model, key), set()).add(bits)
            for j, case in enumerate(cases):
                shape = tuple(case.regs.index(reg) for reg in case.regs)
                semantics = semantic_key(case)
                for i, data in enumerate(inputs):
                    start = (j * len(inputs) + i) * size
                    key = semantics, shape, i
                    if key not in expected:
                        expected[key] = reference(bits, case, data)
                    actual, emitted = guest[start:start+size], host[start:start+size]
                    wanted = expected[key]
                    assert emitted == wanted, (order, cpu, case, i, emitted.hex(), wanted.hex())
                    if semantics in limited:
                        modeled = alternate[start:start+size]
                        assert modeled == wanted and actual[-2:] == wanted[-2:], (
                            order, cpu, case, i, modeled.hex(), actual.hex(), wanted.hex())
                        mismatches += actual != wanted
                    else:
                        assert actual == wanted, (order, cpu, case, i, actual.hex(), wanted.hex())
    if 'ABCD_ARM64_EVIDENCE' in os.environ:
        version = cli.call(emulator, '--version').splitlines()[0]
        values = b''.join(data for group in inputs for data in group)
        case_ids = {c.word: hashlib.sha256(c.asm.encode('ascii')+b'\nret\n'+values).hexdigest() for c in cases}
        def site(case, cpu, lengths):
            limited = oracle_limited.get((cpu, semantic_key(case)), ())
            qualified = [bits for bits in lengths if bits not in limited]
            runtime = dict(environment='linux-user', version=version, cpus=[cpu],
                           vector_bits=qualified, predicate_inputs=len(inputs))
            if limited:
                runtime['oracle_limited_vector_bits'] = sorted(limited)
            return dict(word=case.word, probe=f'{case.name}:{cpu}', case_id=case_ids[case.word],
                        executions=len(qualified)*len(inputs), byte_order=order,
                        oracle='qemu', disabled='requires_sve', runtime=runtime)
        cli.write_evidence(evidence, order, [site(c, cpu, lengths)
            for cpu, lengths in CPU_LENGTHS.items() for c in cases])
    print(order, len(cases), evidence, 'encodings x', len(inputs), 'input groups per CPU/length in', CPU_LENGTHS)
    if oracle_limited:
        excluded = sum(len(oracle_limited.get((cpu, semantic_key(c)), ()))
                       for c in cases for cpu in CPU_LENGTHS) * len(inputs)
        print(order, 'oracle limited:', excluded, 'direct comparisons not credited,', mismatches, 'mismatches')


def run_suite(check, executable, compiler):
    for tool in ('ccache', 'aarch64-linux-gnu-gcc', 'aarch64-linux-gnu-ld', 'aarch64-linux-gnu-objcopy',
                 'qemu-aarch64', 'qemu-aarch64_be'):
        if not shutil.which(tool):
            print('missing:', tool)
            sys.exit(77)
    cli.cli = Path(executable).resolve()
    with tempfile.TemporaryDirectory() as folder:
        cli.root = Path(folder)
        for big in (False, True):
            check(compiler, big)
