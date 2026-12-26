# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Independent A64 encoding fixtures for scalar atomics and RCpc transfers."""

# Indexed by size[31:30]. Byte and halfword transfers use W registers.
_WIDTHS = (('b', 'w'), ('h', 'w'), ('', 'w'), ('', 'x'))
# Mnemonic suffix, acquire, release.
_ORDERS = (('', 0, 0), ('a', 1, 0), ('l', 0, 1), ('al', 1, 1))
# Atomic memory operation field [15:12], including o3 for SWP.
_OPERATIONS = ('ldadd', 'ldclr', 'ldeor', 'ldset', 'ldsmax', 'ldsmin',
               'ldumax', 'ldumin', 'swp')


def _address(base):
    return 'sp' if base == 31 else f'x{base}'


def _atomics():
    # CAS uses A[22], R[15]. Other atomic operations use A[23], R[22].
    for size, (suffix, reg) in enumerate(_WIDTHS):
        for order, acquire, release in _ORDERS:
            base = 31 if size == 3 else 17
            operands = f'{reg}30,{reg}0,[{_address(base)}]'
            fields = (size << 30) | (30 << 16) | (base << 5)
            cas = 0x08a07c00 | fields | (acquire << 22) | (release << 15)
            yield 'lse', f'cas{order}{suffix} {operands}', cas
            atomic = 0x38200000 | fields | (acquire << 23) | (release << 22)
            for opcode, name in enumerate(_OPERATIONS):
                asm = f'{name}{order}{suffix} {operands}'
                yield 'lse', asm, atomic | (opcode << 12)

    # CASP encodes only the first (even) register of each consecutive pair.
    for size, reg in enumerate(('w', 'x')):
        for order, acquire, release in _ORDERS:
            operands = f'{reg}0,{reg}1,{reg}28,{reg}29,[x30]'
            word = (0x08207c00 | (size << 30) | (acquire << 22) |
                    (release << 15) | (30 << 5) | 28)
            yield 'lse', f'casp{order} {operands}', word

    # Store aliases use Rt=ZR with A clear. Rotate widths across opcodes.
    for opcode, name in enumerate(_OPERATIONS[:-1]):
        size = opcode % 4
        suffix, reg = _WIDTHS[size]
        for release in (0, 1):
            mnemonic = 'st' + name[2:] + ('l' if release else '') + suffix
            word = (0x38200000 | (size << 30) | (release << 22) |
                    (1 << 16) | (opcode << 12) | (2 << 5) | 31)
            yield 'lse', f'{mnemonic} {reg}1,[x2]', word


def _rcpc():
    for size, (suffix, reg) in enumerate(_WIDTHS):
        base = 31 if size == 0 else 1
        word = 0x38bfc000 | (size << 30) | (base << 5) | 30
        yield 'rcpc', f'ldapr{suffix} {reg}30,[{_address(base)}]', word

    # Signed imm9[20:12] counts bytes even for wide transfers.
    # opc=0 stores, 1 loads, 2/3 sign-extend to X/W respectively.
    for size, (suffix, reg) in enumerate(_WIDTHS):
        forms = [('stlur' + suffix, reg, 0), ('ldapur' + suffix, reg, 1)]
        if size < 3:
            signed = 'ldapurs' + (suffix or 'w')
            forms.append((signed, 'x', 2))
            if size < 2:
                forms.append((signed, 'w', 3))
        for name, target, opcode in forms:
            offset = (-256, -1, 0, 255)[(size + opcode) % 4]
            base = 31 if offset == -256 else 0
            asm = f'{name} {target}17,[{_address(base)},#{offset}]'
            word = (0x19000000 | (size << 30) | (opcode << 22) |
                    ((offset & 0x1ff) << 12) | (base << 5) | 17)
            yield 'rcpc2', asm, word


def fixtures():
    yield from _atomics()
    yield from _rcpc()
