# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Independent base ARM64 integer encodings for the bare-version matrix."""


def _integer(width):
    reg = 'w' if width == 32 else 'x'
    sf = (width == 64) << 31
    high = width - 1
    # Distinct register fields make accidental operand swaps observable.
    pair = sf | (17 << 5) | 30
    triple = pair | (3 << 16)
    dst, lhs, rhs = f'{reg}30', f'{reg}17', f'{reg}3'
    args = f'{dst},{lhs},{rhs}'
    stack = 'wsp' if width == 32 else 'sp'

    if width == 32:
        for name, op in (('add', 0x11000000), ('sub', 0x51000000)):
            yield f'{name} wsp,wsp,#0', op | 31 << 5 | 31
            yield f'{name} wsp,wsp,#4095,lsl #12', op | 1 << 22 | 4095 << 10 | 31 << 5 | 31
            yield f'{name} wsp,w17,#1', op | 1 << 10 | 17 << 5 | 31
        yield 'add wsp,wsp,w3,uxtw #4', 0x0b200000 | 3 << 16 | 2 << 13 | 4 << 10 | 31 << 5 | 31

    arithmetic = ('add', 'adds', 'sub', 'subs')
    for opc, name in enumerate(arithmetic):
        flags = opc & 1
        dest = f'{reg}zr' if flags else ('sp' if sf else dst)
        rd = 31 if flags or sf else 30
        yield f'{name} {dst},{lhs},#4095', 0x11000000 | opc << 29 | 4095 << 10 | pair
        for imm, shift in ((0, 0), (4095, 12)):
            suffix = ',lsl #12' if shift else ''
            yield (f'{name} {dest},{stack},#{imm}{suffix}',
                   0x11000000 | sf | opc << 29 | (shift // 12) << 22 | imm << 10 | 31 << 5 | rd)
        for kind, shift in enumerate(('lsl', 'lsr', 'asr')):
            amount = (0, 1, high)[kind] if not flags else (high, high, 1)[kind]
            yield (f'{name} {args},{shift} #{amount}',
                   0x0b000000 | opc << 29 | kind << 22 | amount << 10 | triple)
    # Extension selects the source width, independently of the result width.
    for option, extend in enumerate(('uxtb', 'uxth', 'uxtw', 'uxtx',
                                     'sxtb', 'sxth', 'sxtw', 'sxtx')):
        wide = option % 4 == 3
        if wide and width == 32:
            continue
        source = 'x3' if wide else 'w3'
        opc = (option + (option >> 2)) % 4
        name = arithmetic[opc]
        amount = 4 if option & 1 else 0
        yield (f'{name} {dst},{stack},{source},{extend} #{amount}',
               0x0b200000 | sf | opc << 29 | 3 << 16 | option << 13 |
               amount << 10 | 31 << 5 | 30)

    for code, name in enumerate(('and', 'bic', 'orr', 'orn', 'eor', 'eon', 'ands', 'bics')):
        for kind, shift in enumerate(('lsl', 'lsr', 'asr', 'ror')):
            amount = (0, high, 1, width // 2)[(kind + code) % 4]
            yield (f'{name} {args},{shift} #{amount}',
                   0x0a000000 | (code >> 1) << 29 | (code & 1) << 21 |
                   kind << 22 | amount << 10 | triple)

    # Rd=31 selects SP except when flags are set. Rn=31 always reads zero.
    for opc, name in enumerate(('and', 'orr', 'eor', 'ands')):
        out = f'{reg}zr' if opc == 3 else stack
        for rn, source in ((17, lhs), (31, f'{reg}zr')):
            yield (f'{name} {out},{source},#0xff',
                   sf | opc << 29 | 0x12000000 | (width == 64) << 22 | 7 << 10 | rn << 5 | 31)

    # A rotated run of ones repeated across the register. N:imms encodes
    # both the element size and run length. Use the minimal rotation field.
    for size in (2, 4, 8, 16, 32, 64):
        if size > width:
            break
        patterns = [(1, 0), (size - 1, size - 1)]
        if size > 2:
            patterns.append((size // 2, 1))
        for length, rotation in patterns:
            run = (1 << length) - 1
            element = ((run >> rotation) | (run << (size - rotation))) & ((1 << size) - 1)
            mask = element * (((1 << width) - 1) // ((1 << size) - 1))
            opc = (size.bit_length() + rotation) % 4
            name = ('and', 'orr', 'eor', 'ands')[opc]
            imms = (-2 * size & 63) | (length - 1)
            yield (f'{name} {dst},{lhs},#0x{mask:x}',
                   0x12000000 | opc << 29 | (size == 64) << 22 |
                   rotation << 16 | imms << 10 | pair)

    for opc, name in ((0, 'movn'), (2, 'movz'), (3, 'movk')):
        for slot in range(width // 16):
            imm = (0, 65535, 0x8000, 1)[(slot + opc) % 4]
            yield (f'{name} {dst},#{imm},lsl #{16 * slot}',
                   0x12800000 | sf | opc << 29 | slot << 21 | imm << 5 | 30)
    n = (width == 64) << 22
    for opc, name in enumerate(('sbfm', 'bfm', 'ubfm')):
        for rotate, end in ((0, 0), (0, high), (high, 0), (high, high), (8, 7)):
            yield (f'{name} {dst},{lhs},#{rotate},#{end}',
                   0x13000000 | opc << 29 | n | rotate << 16 | end << 10 | pair)
    for amount in (0, high):
        yield f'extr {args},#{amount}', 0x13800000 | n | amount << 10 | triple

    # Immediate shifts are aliases of bitfield and extract encodings.
    for amount in (1, high):
        for name, base, rotate, end in (
                ('lsl', 0x53000000, width - amount, high - amount),
                ('lsr', 0x53000000, amount, high),
                ('asr', 0x13000000, amount, high)):
            yield (f'{name} {reg}0,{lhs},#{amount}',
                   base | sf | n | rotate << 16 | end << 10 | 17 << 5)
        yield (f'ror {dst},{lhs},#{amount}',
               0x13800000 | n | 17 << 16 | amount << 10 | pair)

    for code, name in ((2, 'udiv'), (3, 'sdiv'), (8, 'lslv'), (9, 'lsrv'),
                       (10, 'asrv'), (11, 'rorv')):
        yield f'{name} {args}', 0x1ac00000 | code << 10 | triple
    for code, name in enumerate(('rbit', 'rev16', 'rev32' if sf else 'rev',
                                 'rev', 'clz', 'cls')):
        if code != 3 or sf:
            yield f'{name} {dst},{lhs}', 0x5ac00000 | code << 10 | pair
    for sub, name in enumerate(('madd', 'msub')):
        for acc in (0, 31):
            source = f'{reg}zr' if acc == 31 else f'{reg}0'
            yield f'{name} {args},{source}', 0x1b000000 | sub << 15 | acc << 10 | triple
    for opc, name in enumerate(('adc', 'adcs', 'sbc', 'sbcs')):
        yield f'{name} {args}', 0x1a000000 | opc << 29 | triple
        yield (f'{name} {reg}0,{reg}zr,{reg}zr',
               0x1a000000 | sf | opc << 29 | 31 << 16 | 31 << 5)


def _conditions(width):
    reg = 'w' if width == 32 else 'x'
    sf = (width == 64) << 31
    for cond, cc in enumerate('eq ne cs cc mi pl vs vc hi ls ge lt gt le al nv'.split()):
        field = sf | cond << 12 | 17 << 5
        select = ('csel', 'csinc', 'csinv', 'csneg')[cond % 4]
        yield (f'{select} {reg}30,{reg}17,{reg}3,{cc}',
               0x1a800000 | (cond >> 1 & 1) << 30 | (cond & 1) << 10 |
               3 << 16 | field | 30)
        subtract = cond & 1
        compare = 'ccmp' if subtract else 'ccmn'
        immediate = (cond >> 1) & 1
        operand = (0, 31, 1, 16)[cond >> 2]
        source = f'#{operand}' if immediate else (f'{reg}zr' if operand == 31 else f'{reg}{operand}')
        nzcv = (0, 15, 5, 10)[cond >> 2]
        yield (f'{compare} {reg}17,{source},#{nzcv},{cc}',
               0x3a400000 | subtract << 30 | operand << 16 | immediate << 11 | field | nzcv)
        if width == 32:  # B.cond has no register width.
            yield f'b.{cc} 1f\n1:', 0x54000000 | 1 << 5 | cond


def _branches():
    # Dot-relative expressions exercise displacement limits without padding.
    for link, name in enumerate(('b', 'bl')):
        for delta in (-(1 << 25), -1, 0, (1 << 25) - 1):
            yield f'{name} .{delta * 4:+d}', 0x14000000 | link << 31 | (delta & 0x3ffffff)
    for nonzero, name in enumerate(('cbz', 'cbnz')):
        for sf, reg in enumerate(('w', 'x')):
            for delta in (-(1 << 18), (1 << 18) - 1):
                yield (f'{name} {reg}30,.{delta * 4:+d}',
                       0x34000000 | sf << 31 | nonzero << 24 | (delta & 0x7ffff) << 5 | 30)
    for nonzero, name in enumerate(('tbz', 'tbnz')):
        for bit, delta in ((0, -8192), (31, 8191), (32, -1), (63, 1)):
            reg = 'w' if bit < 32 else 'x'
            yield (f'{name} {reg}0,#{bit},.{delta * 4:+d}',
                   0x36000000 | (bit >> 5) << 31 | nonzero << 24 |
                   (bit & 31) << 19 | (delta & 0x3fff) << 5)
    for opc, name in enumerate(('br', 'blr', 'ret')):
        for rn in (0, 30):
            yield f'{name} x{rn}', 0xd61f0000 | opc << 21 | rn << 5


def fixtures():
    """Yield (feature, single GNU instruction, expected uint32)."""
    for width in (32, 64):
        for asm, word in _integer(width):
            yield 'base', asm, word
        for asm, word in _conditions(width):
            yield 'base', asm, word
    for unsigned, prefix in enumerate(('s', 'u')):
        for sub, name in enumerate(('maddl', 'msubl')):
            yield ('base', f'{prefix}{name} x30,w17,w3,x0',
                   0x9b200000 | unsigned << 23 | 3 << 16 | sub << 15 | 17 << 5 | 30)
        yield ('base', f'{prefix}mulh x30,x17,x3',
               0x9b400000 | unsigned << 23 | 3 << 16 | 31 << 10 | 17 << 5 | 30)
    for asm, word in _branches():
        yield 'base', asm, word
