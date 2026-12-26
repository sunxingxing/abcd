# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Independent ARM64 checked, unprivileged and 128-bit atomic encodings."""

# Acquire and release occupy bits 23 and 22 except in LSUI compare-and-swap.
_ORDERS = ('', 'l', 'a', 'al')


def _checked():
    for pair, feature in enumerate(('the', 'the+d128')):
        tail = 'p' if pair else ''
        compare = 'x2,x3,x8,x9' if pair else 'x2,x8'
        for soft, prefix in enumerate(('rcw', 'rcws')):
            for order, suffix in enumerate(_ORDERS):
                flags = soft << 30 | order << 22 | 17 << 5
                name = prefix + 'cas' + tail + suffix
                yield (feature, f'{name} {compare},[x17]',
                       0x19200800 | flags | pair << 10 | 2 << 16 | 8)

                # Pair updates put the first register in Rt, unlike scalar updates.
                base = 0x19200000 if pair else 0x38200000
                regs = (8 << 16 | 2) if pair else (2 << 16 | 8)
                for opcode, action in enumerate(('clr', 'swp', 'set'), 9):
                    name = prefix + action + tail + suffix
                    yield feature, f'{name} x2,x8,[x17]', base | flags | opcode << 12 | regs


def _lsui():
    # General-register pairs only. The signed imm7 counts doublewords.
    for load, prefix in enumerate(('st', 'ld')):
        for mode, offset in enumerate((-64, 63, -1, 1)):
            name = prefix + ('tp' if mode else 'tnp')
            address = f'[x17],#{offset * 8}' if mode == 1 else f'[x17,#{offset * 8}]'
            if mode == 3:
                address += '!'
            yield (f'{name} x2,x8,{address}',
                   0xe8000000 | mode << 23 | load << 22 | (offset & 127) << 15 |
                   8 << 10 | 17 << 5 | 2)

        for wide, reg in enumerate('wx'):
            for ordered in (0, 1):
                modifier = ('a' if load else 'l') if ordered else ''
                status = '' if load else 'w3,'
                yield (f'{prefix}{modifier}txr {status}{reg}8,[x17]',
                       0x89007c00 | wide << 30 | load << 22 |
                       (31 if load else 3) << 16 | ordered << 15 | 17 << 5 | 8)

    for order, suffix in enumerate(_ORDERS):
        flags = (order >> 1) << 22 | (order & 1) << 15
        for pair, args in enumerate(('x2,x8', 'x2,x3,x8,x9')):
            name = 'casp' if pair else 'cas'
            yield (f'{name}{suffix}t {args},[x17]',
                   0x49807c00 | (1 - pair) << 31 | flags | 2 << 16 | 17 << 5 | 8)
        for wide, reg in enumerate('wx'):
            for opcode, name in ((0, 'ldtadd'), (1, 'ldtclr'), (3, 'ldtset'), (8, 'swpt')):
                yield (f'{name}{suffix} {reg}2,{reg}8,[x17]',
                       0x19200400 | wide << 30 | order << 22 | 2 << 16 |
                       opcode << 12 | 17 << 5 | 8)


def fixtures():
    """Yield (feature, single GNU instruction, expected uint32)."""
    yield from _checked()
    for asm, word in _lsui():
        yield 'lsui', asm, word
    for opcode, name in ((1, 'ldclrp'), (3, 'ldsetp'), (8, 'swpp')):
        for order, suffix in enumerate(_ORDERS):
            yield ('lse128', f'{name}{suffix} x2,x8,[x17]',
                   0x19200000 | order << 22 | 8 << 16 | opcode << 12 | 17 << 5 | 2)
