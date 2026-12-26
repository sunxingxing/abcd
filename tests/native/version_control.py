# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Base, checksum, checked pointer and authenticated control encodings."""


def _authentication():
    for key, letter in enumerate('ab'):
        select = key << 10
        for data, kind in enumerate('id'):
            for auth, action in enumerate(('pac', 'aut')):
                code = 0xdac10000 | auth << 12 | data << 11 | select
                yield f'{action}{kind}{letter} x3,x17', code | 17 << 5 | 3
                yield f'{action}{kind}z{letter} x3', code | 0x23e3
        for link, branch in enumerate(('br', 'blr')):
            code = 0xd61f0800 | link << 21 | select | 17 << 5
            yield f'{branch}a{letter} x17,x3', code | 1 << 24 | 3
            yield f'{branch}a{letter}z x17', code | 31
        yield f'reta{letter}', 0xd65f0bff | select
        yield f'ereta{letter}', 0xd69f0bff | select
        for writeback, units in enumerate((-512, 511)):
            code = 0xf8200400 | key << 23 | writeback << 11 | 17 << 5 | 3
            address = f'[x17,#{units * 8}]' + ('!' if writeback else '')
            yield f'ldra{letter} x3,{address}', code | (units & 512) << 13 | (units & 511) << 12
    yield 'pacga x3,x17,x8', 0x9ac03000 | 8 << 16 | 17 << 5 | 3
    yield 'xpaci x3', 0xdac143e3
    yield 'xpacd x3', 0xdac147e3


def _link_register():
    for key, letter in enumerate('ab'):
        select = key << 10
        yield f'paci{letter}171615', 0xdac18bfe | select
        yield f'auti{letter}171615', 0xdac1bbfe | select
        yield f'paci{letter}sppc', 0xdac1a3fe | select
        yield f'pacnbi{letter}sppc', 0xdac183fe | select
        yield f'auti{letter}sppcr x3', 0xdac1901e | select | 3 << 5
        yield f'reta{letter}sppcr x3', 0xd65f0be0 | select | 3
        yield f'auti{letter}sppc .', 0xf380001f | key << 21
        yield f'reta{letter}sppc .', 0x5500001f | key << 21


def fixtures():
    yield 'base', 'adr x3,.+7', 0x70000023
    yield 'base', 'adrp x3,0', 0x90000003
    yield 'base', 'udf #65535', 0x0000ffff
    for castagnoli, prefix in enumerate(('crc32', 'crc32c')):
        for size, kind in enumerate('bhwx'):
            src = 'x8' if size == 3 else 'w8'
            code = 0x1ac04000 | (size == 3) << 31 | castagnoli << 12 | size << 10
            yield 'crc', f'{prefix}{kind} w3,w17,{src}', code | 8 << 16 | 17 << 5 | 3
    for sub, action in enumerate(('add', 'sub')):
        fields = 8 << 16 | 17 << 5 | 3
        yield 'cpa', f'{action}pt x3,x17,x8,lsl #7', 0x9a003c00 | sub << 30 | fields
        yield 'cpa', f'm{action}pt x3,x17,x8,x5', 0x9b600000 | sub << 15 | 5 << 10 | fields
    yield 'gcs', 'gcsstr x3,[x17]', 0xd91f0c00 | 17 << 5 | 3
    yield 'gcs', 'gcssttr x3,[x17]', 0xd91f1c00 | 17 << 5 | 3
    for asm, word in _authentication():
        yield 'pauth', asm, word
    for asm, word in _link_register():
        yield 'pauth_lr', asm, word
