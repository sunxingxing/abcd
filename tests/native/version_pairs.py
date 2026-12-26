# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Independent ARM64 pair, literal and prefetch encodings for bare versions."""


def _pairs():
    # imm7 counts memory elements. LDPSW writes X registers but reads words.
    # Keep writeback bases distinct from both transfer registers.
    for opc, reg, scale in ((0, 'w', 4), (2, 'x', 8), (1, 'x', 4)):
        for mode in range(4):
            if opc == 1:
                if mode == 0:  # No non-temporal LDPSW.
                    continue
                forms = ((1, 'ldpsw'),)
            else:
                forms = enumerate(('stnp', 'ldnp') if mode == 0 else ('stp', 'ldp'))
            for load, name in forms:
                opcode = 0x28000000 | opc << 30 | mode << 23 | load << 22
                for units, rn, rt, rt2 in ((-64, 31, 0, 30), (0, 17, 31, 3),
                                           (63, 0, 17, 31)):
                    base = 'sp' if rn == 31 else f'x{rn}'
                    first = f'{reg}zr' if rt == 31 else f'{reg}{rt}'
                    second = f'{reg}zr' if rt2 == 31 else f'{reg}{rt2}'
                    offset = units * scale
                    if mode == 1:
                        address = f'[{base}],#{offset}'
                    else:
                        address = f'[{base},#{offset}]' + ('!' if mode == 3 else '')
                    yield (f'{name} {first},{second},{address}',
                           opcode | (units & 127) << 15 | rt2 << 10 | rn << 5 | rt)


def _literals():
    # All literal displacements count four-byte words, including LDR Q.
    integer = (('ldr', 'w'), ('ldr', 'x'), ('ldrsw', 'x'))
    vector_loads = (('ldr', 's'), ('ldr', 'd'), ('ldr', 'q'))
    for vector, forms in enumerate((integer, vector_loads)):
        for opc, (name, reg) in enumerate(forms):
            opcode = 0x18000000 | opc << 30 | vector << 26
            for delta, rt in ((-(1 << 18), 0), (1, 30), ((1 << 18) - 1, 31)):
                dest = f'{reg}zr' if rt == 31 and not vector else f'{reg}{rt}'
                yield f'{name} {dest},.{delta * 4:+d}', opcode | (delta & 0x7ffff) << 5 | rt


def _prefetch():
    # PrfOp = type:level:policy. Sample data, instruction and store hints.
    for hint, code, delta in (('pldl1keep', 0, -(1 << 18)), ('plil2strm', 11, -1),
                              ('pstl3strm', 21, (1 << 18) - 1)):
        yield f'prfm {hint},.{delta * 4:+d}', 0xd8000000 | (delta & 0x7ffff) << 5 | code

    # PRFM has a scaled unsigned imm12. PRFUM takes a signed byte imm9.
    for units in (0, 1, 4095):
        yield f'prfm pldl2keep,[sp,#{units * 8}]', 0xf9800000 | units << 10 | 31 << 5 | 2
    for offset in (-256, -1, 0, 255):
        yield (f'prfum pstl1strm,[x17,#{offset}]',
               0xf8800000 | (offset & 511) << 12 | 17 << 5 | 17)

    for option, reg, extend in ((2, 'w', 'uxtw'), (3, 'x', 'lsl'),
                                (6, 'w', 'sxtw'), (7, 'x', 'sxtx')):
        for scaled in (0, 1):
            index = f'{reg}30,{extend} #{3 * scaled}'
            yield (f'prfm plil1keep,[x17,{index}]',
                   0xf8a00800 | 30 << 16 | option << 13 | scaled << 12 | 17 << 5 | 8)


def fixtures():
    """Yield (feature, single GNU instruction, expected uint32)."""
    for group in (_pairs, _literals, _prefetch):
        for asm, word in group():
            yield 'base', asm, word
