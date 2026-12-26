# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""ARM64 memory operations in consecutive prologue, main, epilogue triples."""


def fixtures():
    # The count is Rn and the source address or fill value is Rs.
    dst, count, source = 30, 17, 3
    fields = 0x19000400 | source << 16 | count << 5 | dst
    operands = f'[x{dst}]!,[x{source}]!,x{count}!'
    # Copy encodes the stage in [23:22]. Each hint pair selects writes,
    # reads or both, independently for unprivileged and non-temporal access.
    for move, prefix in enumerate(('cpyf', 'cpy')):
        for unprivileged, access in enumerate(('', 'wt', 'rt', 't')):
            for nontemporal, hint in enumerate(('', 'wn', 'rn', 'n')):
                word = fields | move << 26 | nontemporal << 14 | unprivileged << 12
                for stage, letter in enumerate('pme'):
                    asm = f'{prefix}{letter}{access}{hint} {operands}'
                    yield 'mops', asm, word | stage << 22

    # Fill reserves [23:22]=11 and moves the stage to [15:14].
    operands = f'[x{dst}]!,x{count}!,x{source}'
    for tagged, prefix in enumerate(('set', 'setg')):
        feature = 'mops+mte' if tagged else 'mops'
        for flags, suffix in enumerate(('', 't', 'n', 'tn')):
            word = fields | tagged << 26 | 3 << 22 | flags << 12
            for stage, letter in enumerate('pme'):
                asm = f'{prefix}{letter}{suffix} {operands}'
                yield feature, asm, word | stage << 14
