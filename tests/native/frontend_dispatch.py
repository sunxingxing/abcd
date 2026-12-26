# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Cross-format option handling and call-convention boundaries on local objects."""
import json
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

import elf_cli as cli


class Dispatch(unittest.TestCase):
    def test_profile(self):
        cli.assemble('probe', cli.function('probe', 'cnt x0,x1\nret'), 'armv8-a+cssc')
        (cli.root / 'probe.o').rename(cli.root / 'probe.abc')
        profile = 'arm64+cssc'
        report = json.loads(cli.call(cli.cli, 'i', '--json', 'probe.abc', '--target-profile', profile))
        self.assertEqual((report['profile'], report['functions']), (profile, 1))
        [entry] = cli.export('probe.abc', 'probe-source', profile=profile)
        self.assertIn('source', entry)
        cli.call(cli.cli, 'i', '--target-profile=arm64', '--target-profile', profile, 'probe.abc', code=2)

    def test_truncated_format(self):
        for size in (1, 2, 3, 4):
            (cli.root / 'truncated.abc').write_bytes(b'\x7fELF'[:size])
            for args in (('i',), ('d', '-o', 'unused')):
                report = json.loads(cli.call(cli.cli, *args, '--json', 'truncated.abc', code=1))
                self.assertEqual((report['format'], report['error']), ('elf', 'truncated_elf'))
                self.assertFalse((cli.root / 'unused').exists())

    def test_indirect_call_boundaries(self):
        # On the equal arm of CMP the carry is set. CMN can produce a
        # zero sum both with and without carry. A resolved target still
        # requires a valid save/restore on each return path.
        cases = (
            ('resolved', 'cmp', 'x19', None),
            ('ambiguous', 'cmn', 'x19', 'unproven_register_target'),
            ('clobbered', 'cmp', 'x9', 'unrestored_register'),
        )
        program = cli.function('leaf', '.Lcallee: ret')
        for name, compare, restored, _ in cases:
            program += cli.function(name, f'''{compare} x0,x1
b.ne 1f
stp x19,x30,[sp,#-16]!
adr x19,.Lcallee
csel x8,x19,x1,cs
blr x8
ldp {restored},x30,[sp],#16
1: ret''')
        for big in (False, True):
            cli.assemble('paths', program, big=big)
            cli.call('aarch64-linux-gnu-ld', '-EB' if big else '-EL', '-e', 'resolved',
                     'paths.o', '-o', 'paths')
            for image in ('paths.o', 'paths'):
                with self.subTest(big=big, image=image):
                    rows = cli.export(image, f'paths-{big}-{image}', 3)
                    entries = {row['symbol']: row for row in rows}
                    self.assertEqual(set(entries), {'leaf', *(case[0] for case in cases)})
                    self.assertIn('source', entries['leaf'])
                    for name, _, _, reason in cases:
                        self.assertEqual(entries[name].get('refused'), reason, name)
                        self.assertEqual('source' in entries[name], reason is None, name)

    def test_exclusive_save_across_indirect_call(self):
        # Equal addends make carry imply signed LT. On the call path,
        # an exclusive store can preserve the prior X19 save but cannot
        # establish a new one or preserve it when storing another value.
        cases = (
            ('same', 'x0', 'x19', None),
            ('other_value', 'x0', 'x1', 'preserved_register_modified'),
            ('other_addend', 'x1', 'x19', 'unproven_register_target'),
        )
        program = cli.function('leaf', '.Lleaf: ret')
        for name, rhs, saved, _ in cases:
            body = (f'cmn x0,{rhs}\nb.cc 1f\nstp x19,x30,[sp,#-16]!\n'
                    f'ldxr x10,[sp]\nstxr w9,{saved},[sp]\nadr x19,.Lleaf\n'
                    'csel x8,x19,x1,lt\nblr x8\nldp x19,x30,[sp],#16\n1: ret')
            program += cli.function(name, body)
        for big in (False, True):
            with self.subTest(big=big):
                cli.assemble('exclusive', program, big=big)
                rows = cli.export('exclusive.o', f'exclusive-{big}', 3)
                entries = {row['symbol']: row for row in rows}
                for name, _, _, reason in cases:
                    self.assertEqual(entries[name].get('refused'), reason, name)
                    self.assertEqual('source' in entries[name], reason is None, name)

    def test_record_options(self):
        cli.assemble('leaf', cli.function('leaf', 'ret'))
        (cli.root / 'ids').write_text('1\n')
        for option in ('--shard=0/2', '--entities=ids', '--performance-method=0', '-j2',
                       '--cpu-policy=auto', '--debug-artifacts', '--performance-summary',
                       '--bundle-anonymous-buffer', '--language-source', '--value-source'):
            with self.subTest(option=option):
                report = json.loads(cli.call(cli.cli, 'd', '--json', 'leaf.o', option, '-o', 'unused', code=2))
                self.assertEqual(report['error'], 'option_requires_abc_input')
                self.assertFalse((cli.root / 'unused').exists())

    def test_variant_pcs(self):
        # No size on the variant alias. Same bytes in a different section
        # must still be eligible for standard PCS recovery.
        for first in (True, False):
            for big in (False, True):
                with self.subTest(first=first, big=big):
                    variant = '.global alt\n.type alt,%function\n.variant_pcs alt\nalt:\n'
                    normal = '.global plain\n.type plain,%function\nplain:\n'
                    program = '.text\n' + (variant + normal if first else normal + variant)
                    program += '.Ltarget:\nadd x0,x0,#1\nret\n.size plain,.-plain\n'
                    program += cli.function('caller', 'stp x29,x30,[sp,#-16]!\nbl .Ltarget\nldp x29,x30,[sp],#16\nret')
                    program += cli.function('tail', 'b .Ltarget')
                    program += '.section .text.other,"ax"\n.type other,%function\nother:\nadd x0,x0,#1\nret\n.size other,.-other\n'
                    cli.assemble('alias', program, big=big)
                    cli.call('aarch64-linux-gnu-ld', '-EB' if big else '-EL', '-e', 'caller',
                             'alias.o', '-o', 'linked')
                    for entry_file in ('alias.o', 'linked'):
                        rows = cli.export(entry_file, f'aliases-{first}-{big}-{entry_file}', 3)
                        entries = {row['symbol']: row for row in rows}
                        self.assertEqual(entries['plain']['refused'], 'unsupported_variant_pcs')
                        self.assertEqual(entries['caller']['refused'], 'unresolved_call_target')
                        self.assertEqual(entries['tail']['refused'], 'external_target')
                        self.assertIn('source', entries['other'])


if __name__ == '__main__':
    for tool in ('aarch64-linux-gnu-gcc', 'aarch64-linux-gnu-ld', 'ccache'):
        if not shutil.which(tool):
            print('missing:', tool)
            sys.exit(77)
    cli.cli = Path(sys.argv.pop(1)).resolve()
    with tempfile.TemporaryDirectory() as root:
        cli.root = Path(root)
        unittest.main()
