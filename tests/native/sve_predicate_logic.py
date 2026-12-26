# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

# Encoding fixtures imported by arm64_coverage_test.py.
from typing import NamedTuple
from sve_predicate_write_fixture import partitions


FORMS = ((0x25004000, 'and'), (0x25004010, 'bic'), (0x25004200, 'eor'), (0x25004210, 'sel'),
         (0x25804000, 'orr'), (0x25804010, 'orn'), (0x25804200, 'nor'), (0x25804210, 'nand'))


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
