# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Compare masked predicate logic against original instructions and a bit model."""
from pathlib import Path
import sys
from typing import NamedTuple

import elf_cli as cli
from sve_length import ARCH, PROFILE
from sve_predicate_write_fixture import ACTIVE_MAX, check_writes, partitions, run_suite


FORMS = ((0x25004000, 'and'), (0x25004010, 'bic'), (0x25004200, 'eor'), (0x25004210, 'sel'),
         (0x25804000, 'orr'), (0x25804010, 'orn'), (0x25804200, 'nor'), (0x25804210, 'nand'))


def fill(value):
    return bytes([value]) * ACTIVE_MAX


INPUTS = (
    (fill(0), fill(0xcc), fill(0xaa), fill(0x5a)),
    (fill(255), fill(255), fill(0), fill(0xa5)),
    (fill(0xf0), fill(0xcc), fill(0xaa), fill(0x23)),
    (fill(0x91), bytes([1]) + fill(0)[1:], fill(0x80), fill(0xcb)),
    (bytes((37*i+73) % 256 for i in range(ACTIVE_MAX)),
     bytes((17*i+17) % 256 for i in range(ACTIVE_MAX)),
     bytes((63*i+239) % 256 for i in range(ACTIVE_MAX)), fill(0xfc)),
)


class Case(NamedTuple):
    name: str
    asm: str
    word: int
    kind: str
    flags: bool
    regs: tuple[int, int, int, int]  # Pg, Pn, Pm, Pd in read/commit order.


def fixtures():
    for base, kind in FORMS:
        for flags in ((False,) if kind == 'sel' else (False, True)):
            mnemonic = kind + ('s' if flags else '')
            for shape in partitions(4):
                for offset in range(16):
                    pg, pn, pm, pd = regs = tuple((5*label + offset) % 16 for label in shape)
                    mask = f'p{pg}' if kind == 'sel' else f'p{pg}/z'
                    word = base | (flags << 22) | (pm << 16) | (pg << 10) | (pn << 5) | pd
                    name = f'{mnemonic}_{pg}_{pn}_{pm}_{pd}'
                    yield Case(name, f'{mnemonic} p{pd}.b,{mask},p{pn}.b,p{pm}.b', word, kind, flags, regs)


def reference(bits, case, data):
    initial = {}
    for reg, value in zip(case.regs, data, strict=True):
        initial.setdefault(reg, int.from_bytes(value, 'little'))
    mask, left, right = (initial[reg] for reg in case.regs[:3])
    result = 0
    governed = []
    for i in range(bits // 8):
        g, a, b = (bool(value & (1 << i)) for value in (mask, left, right))
        if g:
            governed.append(i)
            bit = {'and': a and b, 'bic': a and not b, 'eor': a != b, 'sel': a,
                   'orr': a or b, 'orn': a or not b, 'nor': not (a or b), 'nand': not (a and b)}[case.kind]
        else:
            bit = case.kind == 'sel' and b
        if bit:
            result |= 1 << i
    flags = 9
    if case.flags:
        n = bool(governed and result & (1 << governed[0]))
        c = not governed or not (result & (1 << governed[-1]))
        flags = 8*n + 4*(not (mask & result)) + 2*c
    return result.to_bytes(bits // 64, 'little') + bytes((flags, 0))


def proof_cases(big):
    guarded = ('str x30,[sp,#-16]!\nadr x8,.Lcallee\ncmp xzr,xzr\n{} p8.b,p8/z,p9.b,p10.b\n'
               'csel x8,x8,x0,eq\nblr x8\nldr x30,[sp],#16\nret')
    code = (cli.function('leaf', '.Lcallee: ret') + cli.function('flags_kept', guarded.format('and'))
            + cli.function('flags_killed', guarded.format('ands')))
    cli.assemble('proof_logic', code, ARCH, big=big)
    cli.call('aarch64-linux-gnu-ld', '-EB' if big else '-EL', '-static', '-e', 'leaf', '-o', 'proof', 'proof_logic.o')
    rows = cli.export('proof', 'proof-'+('be' if big else 'le'), 3, profile=PROFILE)
    assert {row['symbol'] for row in rows if 'source' in row} == {'leaf', 'flags_kept'}, rows
    assert {r['symbol']: r['refused'] for r in rows if 'refused' in r} == {
        'flags_killed': 'unproven_register_target'}, rows


def check(compiler, big):
    cases = list(fixtures())
    assert len(cases) == 15 * 15 * 16
    check_writes(compiler, big, cases, INPUTS, reference, lambda c: (c.kind, c.flags),
                 evidence='sve_predicate_logic', proof=proof_cases)


if __name__ == '__main__':
    run_suite(check, sys.argv[1], sys.argv[2])
