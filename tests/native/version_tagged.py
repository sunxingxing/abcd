# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Independent ARM64 tag, ordered transfer, block and range hint encodings."""


def _tags():
    for sub, name in enumerate(('addg', 'subg')):
        # Unsigned granule count and separate four-bit tag adjustment.
        units, tag = ((63, 1), (1, 15))[sub]
        yield ('mte', f'{name} x30,sp,#{16 * units},#{tag}',
               0x91800000 | sub << 30 | units << 16 | tag << 10 | 31 << 5 | 30)

    for name, opcode in (('subp', 0x9ac00000), ('subps', 0xbac00000),
                         ('irg', 0x9ac01000), ('gmi', 0x9ac01400)):
        yield 'mte', f'{name} x30,x17,x3', opcode | 3 << 16 | 17 << 5 | 30

    yield 'mte', 'ldg x30,[sp,#-4096]', 0xd9600000 | 256 << 12 | 31 << 5 | 30
    # Both displacement fields count 16-byte granules. STGP uses signed
    # imm7 and a second data register, other tag stores use signed imm9.
    for mode, syntax in ((1, '[x17],#{}'), (2, '[x17,#{}]'), (3, '[x17,#{}]!')):
        units = (-256, 255, -1)[mode - 1]
        address = syntax.format(units * 16)
        for kind, name in enumerate(('stg', 'stzg', 'st2g', 'stz2g')):
            yield ('mte', f'{name} x30,{address}',
                   0xd9200000 | kind << 22 | (units & 511) << 12 | mode << 10 | 17 << 5 | 30)
        units = (-64, 63, -1)[mode - 1]
        yield ('mte', f'stgp x30,x3,{syntax.format(units * 16)}',
               0x68000000 | mode << 23 | (units & 127) << 15 | 3 << 10 | 17 << 5 | 30)

    for kind, name in ((0, 'stzgm'), (2, 'stgm'), (3, 'ldgm')):
        yield 'mte2', f'{name} x30,[sp]', 0xd9200000 | kind << 22 | 31 << 5 | 30


def _ordered():
    for size, suffix in enumerate(('b', 'h', '', '')):
        reg = 'x' if size == 3 else 'w'
        for load, name in enumerate(('stllr', 'ldlar')):
            yield ('lor', f'{name}{suffix} {reg}30,[x17]',
                   0x089f7c00 | size << 30 | load << 22 | 17 << 5 | 30)

    # RCpc3 scalar transfers always write back. For pairs, bit 12
    # suppresses writeback. Loads post-increment and stores pre-decrement.
    for wide, reg in enumerate(('w', 'x')):
        step = 4 << wide
        for load, (single, pair) in enumerate((('stlr', 'stilp'), ('ldapr', 'ldiapp'))):
            fields = wide << 30 | load << 22 | 17 << 5 | 30
            address = f'[x17],#{step}' if load else f'[x17,#-{step}]!'
            yield 'rcpc3', f'{single} {reg}30,{address}', 0x99800800 | fields
            address = f'[x17],#{2 * step}' if load else f'[x17,#-{2 * step}]!'
            operands = f'{reg}30,{reg}3'
            opcode = 0x99000800 | 3 << 16 | fields
            yield 'rcpc3', f'{pair} {operands},{address}', opcode
            yield 'rcpc3', f'{pair} {operands},[x17]', opcode | 1 << 12

    for name, load, rcpc in (('stlp', 0, 0), ('ldap', 1, 0), ('ldapp', 1, 1)):
        yield ('lscp', f'{name} x30,x3,[sp]',
               0xd9005800 | load << 22 | 3 << 16 | rcpc << 13 | 31 << 5 | 30)


def fixtures():
    """Yield (feature, single GNU instruction, expected uint32)."""
    yield from _tags()
    yield from _ordered()

    # X8 through X15 form the block. Status and address stay outside it.
    for feature, name, op, status in (
            ('ls64', 'ld64b', 13, 31), ('ls64', 'st64b', 9, 31),
            ('ls64_v', 'st64bv', 11, 3), ('ls64_accdata', 'st64bv0', 10, 3)):
        prefix = '' if status == 31 else f'x{status},'
        yield (feature, f'{name} {prefix}x8,[x17]',
               0xf8200000 | status << 16 | op << 12 | 17 << 5 | 8)

    yield 'rprfm', 'rprfm pldkeep,x3,[x17]', 0xf8a04818 | 3 << 16 | 17 << 5
