# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Check predicate lane permutations against original instructions and a group model."""
from pathlib import Path
import struct
import subprocess
import sys
from typing import NamedTuple

import elf_cli as cli
from sve_length import ARCH, PROFILE, WIDTHS
from sve_predicate_write_fixture import ACTIVE_MAX, check_writes, partitions, run_suite


FORMS = ((0x05204000, 'zip'), (0x05204800, 'uzp'), (0x05205000, 'trn'))


def fill(value):
    return bytes([value]) * ACTIVE_MAX


INPUTS = (
    (fill(0), fill(255), fill(0x67)),
    (fill(255), fill(0), fill(0x15)),
    (fill(0xee), fill(0xaa), fill(0x9c)),
    (bytes((37*i+143) % 256 for i in range(ACTIVE_MAX)),
     bytes((103*i+37) % 256 for i in range(ACTIVE_MAX)), fill(0x73)),
    (bytes((i ^ 0x85) for i in range(ACTIVE_MAX)),
     bytes((0xa6 ^ (7*i)) for i in range(ACTIVE_MAX)), fill(0xc4)),
)


class Case(NamedTuple):
    name: str
    asm: str
    word: int
    kind: str
    part: int
    width: int
    regs: tuple[int, int, int]  # Pn, Pm, Pd in read/commit order.


def fixtures():
    for base, kind in FORMS:
        for part in (0, 1):
            mnemonic = f'{kind}{part+1}'
            for size, (suffix, width) in enumerate(zip('bhsd', WIDTHS, strict=True)):
                for shape in partitions(3):
                    for offset in range(16):
                        pn, pm, pd = regs = tuple((5*label + offset) % 16 for label in shape)
                        word = base | (size << 22) | (pm << 16) | (part << 10) | (pn << 5) | pd
                        name = f'{mnemonic}_{suffix}_{pn}_{pm}_{pd}'
                        yield Case(name, f'{mnemonic} p{pd}.{suffix},p{pn}.{suffix},p{pm}.{suffix}',
                                   word, kind, part, width, regs)


def reference(bits, case, data):
    initial = {}
    for reg, value in zip(case.regs, data, strict=True):
        initial.setdefault(reg, int.from_bytes(value, 'little'))
    group_bits = case.width // 8
    mask = (1 << group_bits) - 1
    def groups(reg):
        raw = initial[reg]
        return [(raw >> i) & mask for i in range(0, bits // 8, group_bits)]
    left, right = (groups(reg) for reg in case.regs[:2])
    if case.kind == 'uzp':
        order = left[case.part::2] + right[case.part::2]
    elif case.kind == 'zip':
        half = len(left) // 2
        first = case.part * half
        order = [value for pair in zip(left[first:first+half], right[first:first+half], strict=True) for value in pair]
    else:
        order = [value for pair in zip(left[case.part::2], right[case.part::2], strict=True) for value in pair]
    value = sum(group << (i*group_bits) for i, group in enumerate(order))
    return value.to_bytes(bits // 64, 'little') + bytes((9, 0))


def proof_cases(big):
    # A write to P0 must not break the live D0-to-X9 address proof.
    code = (cli.function('leaf', '.Lleaf: ret')
            + cli.function('vector_target', 'str x30,[sp,#-16]!\nadr x8,.Lleaf\nfmov d0,x8\n'
                           'zip1 p0.s,p8.s,p2.s\nfmov x9,d0\nblr x9\nldr x30,[sp],#16\nret')
            + cli.function('gpr_target', 'adr x8,1f\ntrn2 p8.b,p8.b,p4.b\nbr x8\n1: ret'))
    cli.assemble('proof_permutes', code, ARCH, big=big)
    cli.call('aarch64-linux-gnu-ld', '-EB' if big else '-EL', '-static', '-e', 'leaf', '-o', 'proof', 'proof_permutes.o')
    rows = cli.export('proof', 'proof-'+('be' if big else 'le'), profile=PROFILE)
    assert {row['symbol'] for row in rows if 'source' in row} == {'leaf', 'vector_target', 'gpr_target'}, rows


# QEMU 10.2.1 and 11.1.4 disagree on UZP at these VLs. The all-one
# control has a characteristic zero tail in each half. Keep the raw
# execution but use a separate general-register reference when it fails.
UZP_TAIL = {640: 8, 768: 8, 896: 4, 1664: 8, 1792: 8, 1920: 4}


def setup_oracle_control(big, samples):
    code = ['.text', '.global _start', '_start:', 'adr x19,buffer', 'rdvl x0,#1',
            'str x0,[x19],#8', 'ptrue p0.b']
    cases = [(part, suffix, width) for part in (0, 1) for suffix, width in zip('bhsd', WIDTHS, strict=True)]
    for part, suffix, _ in cases:
        code.extend((f'uzp{part+1} p1.{suffix},p0.{suffix},p0.{suffix}', 'str p1,[x19]', 'addpl x19,x19,#1'))
    code.extend(('adr x1,buffer', 'sub x2,x19,x1', 'mov x0,#1', 'mov x8,#64', 'svc #0',
                 'mov x0,#0', 'mov x8,#93', 'svc #0', '.bss', '.balign 8',
                 f'buffer: .skip {8 + len(cases)*ACTIVE_MAX}'))
    cli.assemble('uzp_control', '\n'.join(code)+'\n', ARCH, big=big)
    endian_arg = '-EB' if big else '-EL'
    cli.call('aarch64-linux-gnu-ld', endian_arg, '-static', '-o', 'uzp_control', 'uzp_control.o')

    alternate = []
    for case in samples:
        pn, pm, pd = case.regs
        body = case.asm + '\nret'
        if case.kind == 'uzp':
            # The two raw predicates are transported with LDR/STR only;
            # the C reference never executes an SVE permutation.
            body = (f'sub sp,sp,#112\nmrs x9,nzcv\nstp x30,x9,[sp,#96]\nstr p{pn},[sp]\n'
                    f'add x1,sp,#32\nstr p{pm},[x1]\nmov x0,sp\nadd x2,sp,#64\nrdvl x3,#1\nlsr x3,x3,#3\n'
                    f'mov w4,#{case.width//8}\nmov w5,#{case.part}\nbl reference_uzp\n'
                    f'add x2,sp,#64\nldr p{pd},[x2]\nldp x30,x9,[sp,#96]\nadd sp,sp,#112\nmsr nzcv,x9\nret')
        alternate.append(cli.function(case.name, body))
    cli.assemble('scalar_permutes', ''.join(alternate), ARCH, big=big)
    src = Path(__file__).with_name('sve_predicate_uzp_reference.c').resolve()
    options = ['-mbig-endian'] if big else []
    cli.call('ccache', 'aarch64-linux-gnu-gcc', *options, '-O2', '-ffreestanding', '-fno-builtin',
             '-fno-stack-protector', '-mgeneral-regs-only', '-c', src, '-o', 'scalar_uzp.o')
    cli.call('aarch64-linux-gnu-ld', endian_arg, '-static', '-o', 'scalar_guest',
             'driver.o', 'scalar_permutes.o', 'scalar_uzp.o')

    def check_oracle(emulator, cpu, model, bits):
        if model != 'max' or bits not in UZP_TAIL:
            return set(), b''
        guest = subprocess.check_output([emulator, '-cpu', cpu, 'uzp_control'], cwd=cli.root)
        endian = '>' if big else '<'
        assert struct.unpack_from(endian+'Q', guest)[0] * 8 == bits
        size = bits // 64
        assert len(guest) == 8 + len(cases)*size
        half = bits // 16
        keep = (1 << (half - UZP_TAIL[bits])) - 1
        omission = (keep | (keep << half)).to_bytes(size, 'little')
        limited = set()
        for i, (part, _, width) in enumerate(cases):
            actual = guest[8+i*size:8+(i+1)*size]
            if actual == bytes([255])*size:
                continue
            assert actual == omission, (cpu, part, width, actual.hex(), omission.hex())
            limited.add(('uzp', part, width))
        if not limited:
            return set(), b''
        scalar = subprocess.check_output([emulator, '-cpu', cpu, 'scalar_guest'], cwd=cli.root)
        assert scalar[:8] == guest[:8], (cpu, scalar[:8], guest[:8])
        return limited, scalar[8:]

    return check_oracle


def check(compiler, big):
    cases = list(fixtures())
    assert len(cases) == 6 * 4 * 5 * 16
    check_writes(compiler, big, cases, INPUTS, reference, lambda c: (c.kind, c.part, c.width),
                 evidence='sve_predicate_permute', proof=proof_cases, oracle_control=setup_oracle_control)


if __name__ == '__main__':
    run_suite(check, sys.argv[1], sys.argv[2])
