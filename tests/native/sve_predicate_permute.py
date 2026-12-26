# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

# Encoding fixtures imported by arm64_coverage_test.py.
from typing import NamedTuple
from sve_length import WIDTHS
from sve_predicate_write_fixture import partitions


FORMS = ((0x05204000, 'zip'), (0x05204800, 'uzp'), (0x05205000, 'trn'))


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
