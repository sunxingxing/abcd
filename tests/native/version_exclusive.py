# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Base ARM64 exclusive and acquire/release integer transfers."""


def _register(width, number):
    return width + ('zr' if number == 31 else str(number))


def fixtures():
    """Yield independent (feature, GNU instruction, encoding) triples."""
    for size, suffix in enumerate(('b', 'h', '', '')):
        width = 'x' if size == 3 else 'w'
        # Rt, Rn, Rs. Register 31 is SP for addresses and ZR for data/status.
        for data, base, status in ((0, 30, 17), (30, 17, 31), (31, 31, 0)):
            address = 'sp' if base == 31 else f'x{base}'
            operands = f'{_register(width, data)},[{address}]'
            # Single transfers reserve Rt2 as 31. Only exclusive stores use Rs.
            word = 0x08000000 | size << 30 | 31 << 10 | base << 5 | data
            store = word | status << 16
            load = word | 1 << 22 | 31 << 16
            for ordered, (ld, st) in enumerate((('ldxr', 'stxr'), ('ldaxr', 'stlxr'))):
                yield 'base', f'{ld}{suffix} {operands}', load | ordered << 15
                asm = f"{st}{suffix} {_register('w', status)},{operands}"
                yield 'base', asm, store | ordered << 15

            # Non-exclusive acquire/release uses o2=1, o0=1 and no status.
            release = word | 1 << 23 | 31 << 16 | 1 << 15
            yield 'base', f'stlr{suffix} {operands}', release
            yield 'base', f'ldar{suffix} {operands}', release | 1 << 22

    # Pair transfers have independent Rt and Rt2, with no adjacency constraint.
    # Keep the status distinct from both data registers and the address.
    for size, width in enumerate(('w', 'x'), start=2):
        for first, second, base, status in ((0, 30, 17, 31), (31, 3, 30, 0), (9, 31, 31, 30)):
            address = 'sp' if base == 31 else f'x{base}'
            operands = f'{_register(width, first)},{_register(width, second)},[{address}]'
            word = 0x08200000 | size << 30 | second << 10 | base << 5 | first
            for ordered, (ld, st) in enumerate((('ldxp', 'stxp'), ('ldaxp', 'stlxp'))):
                fields = word | ordered << 15
                yield 'base', f'{ld} {operands}', fields | 1 << 22 | 31 << 16
                asm = f"{st} {_register('w', status)},{operands}"
                yield 'base', asm, fields | status << 16
