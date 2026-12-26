# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Independent base ARM64 single integer transfer encodings."""


def _forms():
    # size selects the memory width. For signed loads opc selects the
    # destination width independently of the number of bytes read.
    for size, suffix in enumerate(('b', 'h', '', '')):
        reg = 'x' if size == 3 else 'w'
        yield size, 0, 'st', suffix, reg
        yield size, 1, 'ld', suffix, reg
        if size < 3:
            yield size, 2, 'ld', 's' + (suffix or 'w'), 'x'
        if size < 2:
            yield size, 3, 'ld', 's' + suffix, 'w'


def fixtures():
    """Yield (feature, single GNU instruction, expected uint32)."""
    for size, opc, action, suffix, reg in _forms():
        fields = size << 30 | opc << 22
        name = action + 'r' + suffix
        # Unsigned imm12 is scaled by the access size. Register 31 means
        # SP in the address and the zero register in the transfer field.
        yield 'base', f'{name} {reg}zr,[sp]', 0x39000000 | fields | 31 << 5 | 31
        operands = fields | 17 << 5 | 30
        yield ('base', f'{name} {reg}30,[x17,#{4095 << size}]',
               0x39000000 | operands | 4095 << 10)

        # Signed imm9 counts bytes in all four modes. Keep Rn distinct
        # from Rt for writeback, including when the transfer uses W30.
        for offset in (-256, 255):
            word = 0x38000000 | operands | (offset & 511) << 12
            address = f'[x17,#{offset}]'
            yield 'base', f'{action}ur{suffix} {reg}30,{address}', word
            yield 'base', f'{name} {reg}30,[x17],#{offset}', word | 1 << 10
            yield 'base', f'{action}tr{suffix} {reg}30,{address}', word | 2 << 10
            yield 'base', f'{name} {reg}30,{address}!', word | 3 << 10

        # For byte accesses explicit #0 sets S even though the scale is 1.
        for option, index, extend in ((2, 'w3', 'uxtw'), (3, 'x3', 'lsl'),
                                      (6, 'w3', 'sxtw'), (7, 'x3', 'sxtx')):
            word = 0x38200800 | operands | 3 << 16 | option << 13
            plain = index if extend == 'lsl' else f'{index},{extend}'
            yield 'base', f'{name} {reg}30,[x17,{plain}]', word
            yield ('base', f'{name} {reg}30,[x17,{index},{extend} #{size}]',
                   word | 1 << 12)
