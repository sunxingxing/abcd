# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Check two independent axes: GNU as bare revisions and explicit ABCD profiles."""
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

from sve_predicate import fixtures as predicate_fixtures
from sve_predicate_logic import fixtures as predicate_logic_fixtures
from sve_predicate_permute import fixtures as predicate_permute_fixtures
from sve_predicate_reads import fixtures as predicate_read_fixtures


VERSIONS = {8: 10, 9: 8}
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
                           '-c', source, '-o', output], capture_output=True, text=True)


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
            supported = []
            for major, versions in VERSIONS.items():
                for minor in range(versions):
                    arch = version(major, minor)
                    source.write_text('.text\nnop\n')
                    baseline = assemble(arch, source, output)
                    if baseline.returncode:
                        self.fail(f'no assembler evidence for {arch}: {baseline.stderr}')
                    supported.append((major, minor, arch))
            for feature, mnemonic, boundaries in CASES:
                source.write_text(f'.text\n{mnemonic}\nret\n')
                words = set()
                for major, minor, arch in supported:
                    with self.subTest(feature=feature, architecture=arch):
                        first = boundaries[major - 8]
                        active = first is not None and minor >= first
                        result = assemble(arch, source, output)
                        self.assertEqual(result.returncode == 0, active, result.stderr)
                        if active:
                            word, ret = struct.unpack('<II', encoded_text(output, image))
                            self.assertEqual(ret, 0xd65f03c0)
                            words.add(word)
                self.assertEqual(len(words), 1, feature)
                word, = words
                lower = {'rcpc2': 'arm64+rcpc', 'i8mm': 'arm64+dotprod',
                         'cmpbr': 'arm64+hbc', 'flagm2': 'arm64+flagm'}.get(feature, 'arm64')
                probes += [(f'arm64+{feature}', word, 'accepted'),
                           (lower, word, f'requires_{feature}')]
                if feature == 'rcpc':
                    probes.append(('arm64+rcpc3', word, 'accepted'))
            # CHKFEAT has an architected NOP fallback. A blanket expectation
            # of acceptance or a decoder that always returns NOP is insufficient.
            probes += [('arm64', 0xd503251f, 'requires_chk'),
                       ('arm64+chk', 0xd503251f, 'nop'),
                       ('arm64+chk+gcs', 0xd503251f, 'accepted')]
            requests = ''.join(f'{profile} {word}\n' for profile, word, _ in probes)
            responses = subprocess.run([decoder, '--probe-profiles'], input=requests,
                                       capture_output=True, text=True, check=True).stdout.splitlines()
            self.assertEqual(len(responses), len(probes))
            for (profile, word, expected), actual in zip(probes, responses):
                with self.subTest(profile=profile, word=hex(word)):
                    self.assertEqual(actual, expected)
            print(f'{len(supported)} bare versions x {len(CASES)} encodings; '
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
