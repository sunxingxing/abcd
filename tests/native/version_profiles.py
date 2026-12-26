# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Check two independent axes: GNU as bare revisions and explicit ABCD profiles."""
from pathlib import Path
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

from version_extensions import fixtures as extension_fixtures
from version_memory import fixtures as memory_fixtures
from version_exclusive import fixtures as exclusive_fixtures
from version_pairs import fixtures as pair_fixtures
from version_scalar import fixtures as scalar_fixtures
from version_transfer import fixtures as transfer_fixtures
from sve_predicate import fixtures as predicate_fixtures
from sve_predicate_logic import fixtures as predicate_logic_fixtures
from sve_predicate_permute import fixtures as predicate_permute_fixtures
from sve_predicate_reads import fixtures as predicate_read_fixtures


VERSIONS = {8: 10, 9: 8}
GENERATORS = ((scalar_fixtures, 411), (extension_fixtures, 135),
              (memory_fixtures, 201), (exclusive_fixtures, 96),
              (pair_fixtures, 93), (transfer_fixtures, 234))
# First bare GNU as acceptance on each architecture line; None means no
# revision in this matrix. These are not inferred from the ABCD decoder.
# Keep a fixed instruction for each row so opposite revisions must encode
# the same word, not merely assemble to something.
CASES = (
    ('hbc', 'bc.eq 1f\n1:', (8, 3)),
    ('cssc', 'cnt x0,x1', (9, 4)),
    ('cmpbr', 'cbbge w0,w1,1f\n1:', (None, 6)),
    ('i8mm', 'smmla v0.4s,v1.16b,v2.16b', (6, 1)),
    ('rcpc', 'ldapr x0,[x1]', (3, 0)),
    ('rcpc2', 'ldapur x0,[x1,#8]', (4, 0)),
    ('flagm', 'cfinv', (4, 0)),
    ('flagm2', 'axflag', (5, 0)),
    ('sb', 'sb', (5, 0)),
    ('sve', 'cntb x0', (None, 0)),
    ('sve', 'rdvl x0, #-32', (None, 0)),
    ('sve', 'addvl x0,sp,#31', (None, 0)),
    ('sve', 'addpl x0,x1,#-32', (None, 0)),
    ('sve', 'incb x0,all,mul #16', (None, 0)),
    ('sve', 'decd xzr,pow2', (None, 0)),
    ('sve', 'ptrue p7.s,mul3', (None, 0)),
    ('sve', 'ptrues p5.d,vl2', (None, 0)),
    ('sve', 'pfalse p15.b', (None, 0)),
    ('sve', 'ptest p15,p8.b', (None, 0)),
    ('sve', 'cntp x17,p9,p10.s', (None, 0)),
    ('sve', 'ands p15.b,p8/z,p9.b,p10.b', (None, 0)),
    ('sve', 'nors p0.b,p15/z,p1.b,p2.b', (None, 0)),
    ('sve', 'sel p1.b,p2,p3.b,p4.b', (None, 0)),
    ('sve', 'zip2 p7.d,p5.d,p2.d', (None, 0)),
    ('sve', 'uzp1 p2.h,p2.h,p7.h', (None, 0)),
    ('sve', 'trn2 p15.s,p0.s,p1.s', (None, 0)),
)


def version(major, minor):
    return f'armv{major}' + (f'.{minor}' if minor else '') + '-a'


def assemble(arch, source, output):
    return subprocess.run(['ccache', 'aarch64-linux-gnu-gcc', f'-Wa,-march={arch}',
                           '-c', source, '-o', output], capture_output=True, text=True,
                          env=dict(os.environ, LC_ALL='C'))


def encoded_text(output, image):
    subprocess.run(['aarch64-linux-gnu-objcopy', '-O', 'binary',
                    '-j', '.text', output, image], check=True)
    return image.read_bytes()


class Versions(unittest.TestCase):
    def test_bare_versions_and_feature_profiles(self):
        probes = []
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            output = root / 'probe.o'
            image = root / 'probe.bin'
            source = root / 'test.S'
            # Keep the original per-revision probes; allow a generated
            # fixture to supply an independent word for the same spelling.
            boundaries = {'base': (0, 0), 'lse': (1, 0)}
            cases = {}
            for feature, asm, first in CASES:
                self.assertEqual(boundaries.setdefault(feature, first), first)
                cases[feature, asm] = None
            generated = set()
            for fixtures, count in GENERATORS:
                before = len(generated)
                for feature, asm, word in fixtures():
                    self.assertIn(feature, boundaries)
                    self.assertNotIn(word, generated, (feature, asm, hex(word)))
                    self.assertIsNone(cases.get((feature, asm)), (feature, asm))
                    generated.add(word)
                    cases[feature, asm] = word
                self.assertEqual(len(generated) - before, count, fixtures.__module__)

            observed = {}
            for major, versions in VERSIONS.items():
                for minor in range(versions):
                    arch = version(major, minor)
                    enabled, disabled = [], []
                    for key in cases:
                        first = boundaries[key[0]][major - 8]
                        active = first is not None and minor >= first
                        (enabled if active else disabled).append(key)

                    # Each fixture is exactly one word. A numeric branch
                    # label immediately after the instruction is local.
                    source.write_text('.text\n' + ''.join(asm + '\n' for _, asm in enabled) + 'ret\n')
                    result = assemble(arch, source, output)
                    self.assertEqual(result.returncode, 0, (arch, result.stderr))
                    words = struct.unpack(f'<{len(enabled)+1}I', encoded_text(output, image))
                    self.assertEqual(words[-1], 0xd65f03c0)
                    for key, word in zip(enabled, words):
                        expected = cases[key]
                        if expected is not None:
                            self.assertEqual(word, expected, (arch, key, hex(word), hex(expected)))
                        self.assertEqual(observed.setdefault(key, word), word, (arch, key))

                    if disabled:
                        lines = ['.text']
                        expected_lines = {}
                        for key in disabled:
                            expected_lines[len(lines) + 1] = key
                            lines.extend(key[1].splitlines())
                        source.write_text('\n'.join(lines) + '\n')
                        result = assemble(arch, source, output)
                        self.assertNotEqual(result.returncode, 0, arch)
                        rejected = set()
                        for line in result.stderr.splitlines():
                            if ': Error:' not in line:
                                continue
                            match = re.search(r':(\d+): Error: selected processor does not support ', line)
                            self.assertIsNotNone(match, (arch, line))
                            rejected.add(int(match[1]))
                        self.assertEqual(rejected, set(expected_lines),
                                         (arch, [key for n, key in expected_lines.items()
                                                 if n not in rejected]))

            self.assertEqual(observed.keys(), cases.keys())
            for (feature, asm), word in observed.items():
                if feature == 'base':
                    kind = 'prefetch' if asm.startswith(('prfm ', 'prfum ')) else 'accepted'
                    probes.append(('arm64', word, kind))
                    continue
                lower = {'rcpc2': 'arm64+rcpc', 'i8mm': 'arm64+dotprod',
                         'cmpbr': 'arm64+hbc', 'flagm2': 'arm64+flagm'}.get(feature, 'arm64')
                probes += [(f'arm64+{feature}', word, 'accepted'),
                           (lower, word, f'requires_{feature}')]
                for higher in {'rcpc': ('rcpc2', 'rcpc3'), 'rcpc2': ('rcpc3',),
                               'lse': ('lse128',), 'flagm': ('flagm2',)}.get(feature, ()):
                    probes.append((f'arm64+{higher}', word, 'accepted'))
            # CHKFEAT has an architected NOP fallback. A blanket expectation
            # of acceptance or a decoder that always returns NOP is insufficient.
            probes += [('arm64', 0xd503251f, 'requires_chk'),
                       ('arm64+chk', 0xd503251f, 'nop'),
                       ('arm64+chk+gcs', 0xd503251f, 'accepted')]
            probes.sort()
            requests = ''.join(f'{profile} {word}\n' for profile, word, _ in probes)
            responses = subprocess.run([decoder, '--probe-profiles'], input=requests,
                                       capture_output=True, text=True, check=True).stdout.splitlines()
            self.assertEqual(len(responses), len(probes))
            for (profile, word, expected), actual in zip(probes, responses):
                with self.subTest(profile=profile, word=hex(word)):
                    self.assertEqual(actual, expected)
            print(f'{sum(VERSIONS.values())} bare versions x {len(cases)} fixtures, {len(set(observed.values()))} distinct words; '
                  f'{len(probes)} explicit profile probes (not execution coverage)')

    def test_predicate_words_with_explicit_sve(self):
        cases = [*predicate_fixtures(), *predicate_read_fixtures(range(32)),
                 *predicate_logic_fixtures(), *predicate_permute_fixtures()]
        expected = b''.join(struct.pack('<I', word) for _, _, word, *_ in cases)
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            source, output, image = (root / name for name in ('pred.S', 'pred.o', 'pred.bin'))
            source.write_text('.text\n' + ''.join(asm + '\n' for _, asm, *_ in cases))
            for major, versions in VERSIONS.items():
                for minor in range(versions):
                    arch = version(major, minor) + '+sve'
                    with self.subTest(architecture=arch):
                        result = assemble(arch, source, output)
                        self.assertEqual(result.returncode, 0, result.stderr)
                        self.assertEqual(encoded_text(output, image), expected)
        print(f'{sum(VERSIONS.values())} explicit +sve versions x {len(cases)} predicate words '
              '(assembler agreement, not execution coverage)')


if __name__ == '__main__':
    for tool in ('ccache', 'aarch64-linux-gnu-gcc', 'aarch64-linux-gnu-objcopy'):
        if not shutil.which(tool):
            print('missing version evidence:', tool)
            sys.exit(77)
    decoder = Path(sys.argv.pop(1)).resolve()
    unittest.main()
