# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Single-instruction GNU as probes with independently packed ARM64 words."""


def _cssc():
    for width, sf in (('w', 0), ('x', 1 << 31)):
        for opcode, name in enumerate(('ctz', 'cnt', 'abs'), start=6):
            word = sf | 0x5ac00000 | (opcode << 10) | (30 << 5)
            yield 'cssc', f'{name} {width}0,{width}30', word

        for opcode, name in enumerate(('smax', 'umax', 'smin', 'umin')):
            registers = (17 << 5) | 30
            word = sf | 0x1ac06000 | (opcode << 10) | (1 << 16) | registers
            yield 'cssc', f'{name} {width}30,{width}17,{width}1', word

            # The same imm8 bit patterns straddle the signed/unsigned split.
            limits = (-128, -1, 0, 127) if name.startswith('s') else (0, 127, 128, 255)
            for value in limits:
                word = sf | 0x11c00000 | (opcode << 18) | ((value & 255) << 10) | registers
                yield 'cssc', f'{name} {width}30,{width}17,#{value}', word


def _branch(offset, bits):
    """Return a local target and the signed word displacement in bits [bits+4:5]."""
    if not -(1 << (bits - 1)) <= offset < (1 << (bits - 1)):
        raise ValueError('branch displacement out of range')
    target = '1f\n1:' if offset == 1 else f'.{4 * offset:+d}'
    return target, (offset & ((1 << bits) - 1)) << 5


def _cmpbr():
    # Register comparisons have GE/HS where immediates have LT/LO.
    # Byte and halfword comparisons use W registers and a size selector.
    pairs = (('gt', 0), ('ge', 1), ('hi', 2), ('hs', 3), ('eq', 6), ('ne', 7))
    target, displacement = _branch(1, 9)
    for prefix, width, size in (('cbb', 'w', 2 << 14), ('cbh', 'w', 3 << 14),
                                ('cb', 'w', 0), ('cb', 'x', 1 << 31)):
        for relation, code in pairs:
            word = 0x74000000 | size | (code << 21) | (30 << 16) | displacement | 3
            yield 'cmpbr', f'{prefix}{relation} {width}3,{width}30,{target}', word

    immediate = (('gt', 0), ('lt', 1), ('hi', 2), ('lo', 3), ('eq', 6), ('ne', 7))
    for width, sf in (('w', 0), ('x', 1 << 31)):
        for relation, code in immediate:
            for value in (0, 63):
                word = sf | 0x75000000 | (code << 21) | (value << 15) | displacement | 17
                yield 'cmpbr', f'cb{relation} {width}17,#{value},{target}', word

    # GNU aliases adjust the bound by one. Choose a different Rn to keep
    # these distinct from the direct imm6 encodings above.
    for name, width, bound, code, adjust in (
            ('ge', 'w', 64, 0, -1), ('hs', 'x', 1, 2, -1),
            ('le', 'x', -1, 1, 1), ('ls', 'w', 62, 3, 1)):
        sf = int(width == 'x') << 31
        word = sf | 0x75000000 | (code << 21) | ((bound + adjust) << 15) | displacement
        yield 'cmpbr', f'cb{name} {width}0,#{bound},{target}', word

    # Exercise both ends of imm9 without emitting padding or a second word.
    for offset in (-256, 255):
        target, displacement = _branch(offset, 9)
        yield 'cmpbr', f'cbgt x0,xzr,{target}', 0xf4000000 | (31 << 16) | displacement
        yield 'cmpbr', f'cblt w0,#32,{target}', 0x75000000 | (1 << 21) | (32 << 15) | displacement


def _flags():
    for feature, name, opcode in (('flagm', 'cfinv', 0), ('flagm2', 'xaflag', 1),
                                  ('flagm2', 'axflag', 2)):
        yield feature, name, 0xd500401f | (opcode << 5)
    for size, name in enumerate(('setf8', 'setf16')):
        for reg, number in (('w0', 0), ('wzr', 31)):
            yield 'flagm', f'{name} {reg}', 0x3a00080d | (size << 14) | (number << 5)
    # Separate mask and rotation boundaries, including each individual NZCV bit.
    for rotate, mask in ((0, 0), (1, 1), (31, 2), (32, 4), (63, 8), (63, 15)):
        word = 0xba000400 | (rotate << 15) | (17 << 5) | mask
        yield 'flagm', f'rmif x17,#{rotate},#{mask}', word


def _branches():
    conditions = 'eq ne cs cc mi pl vs vc hi ls ge lt gt le al nv'.split()
    target, displacement = _branch(1, 19)
    for code, condition in enumerate(conditions):
        yield 'hbc', f'bc.{condition} {target}', 0x54000010 | displacement | code
    # B.cond controls isolate the consistency bit at both imm19 limits.
    for offset in (-(1 << 18), (1 << 18) - 1):
        target, displacement = _branch(offset, 19)
        word = 0x54000000 | displacement | 1
        yield 'base', f'b.ne {target}', word
        yield 'hbc', f'bc.ne {target}', word | (1 << 4)


def fixtures():
    """Yield unique (feature, assembly, uint32) probes in stable order."""
    seen = set()
    for group in (_cssc, _cmpbr, _flags, _branches):
        for feature, asm, word in group():
            if not 0 <= word < 1 << 32 or word in seen:
                raise ValueError(f'invalid or repeated encoding {word:#x} for {asm}')
            seen.add(word)
            yield feature, asm, word
