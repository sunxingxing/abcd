#!/usr/bin/env python3
"""Bounded regressions for selection-owned prefixes and call boundaries.

The real bytecode is the engine's sole input. This test is optional when the
local application sample is absent; it never runs a full application sweep.
"""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
INPUT = ROOT / 'samples/big.abc'
CLI = Path(os.environ.get('ABCD_SOURCE_TOOL', ROOT / 'build/regression/abc_structure'))
RECORDS = (4419798, 7119967, 7127649, 7217283, 7237240, 7251082, 7273810,
           7308923, 7400986, 7450746, 7606439, 7642849, 7733854, 7820225, 7911826, 7993851, 8049658,
           8053042)
INPUT_SHA256 = 'd22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242'


class DecisionPrefix(unittest.TestCase):
    @unittest.skipUnless(INPUT.is_file(), 'local big.abc sample is absent')
    def test_complete_record(self):
        digest = hashlib.sha256()
        with INPUT.open('rb') as stream:
            for chunk in iter(lambda: stream.read(1024 * 1024), b''):
                digest.update(chunk)
        self.assertEqual(digest.hexdigest(), INPUT_SHA256)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            targets = root / 'targets'
            targets.write_text(''.join(f'{record}\n' for record in RECORDS))
            output = root / 'output'
            subprocess.run([CLI, INPUT, output, '--value-source', '--entities', targets],
                           check=True, capture_output=True, timeout=60)
            manifest = json.loads((output / 'manifest.json').read_text())
            self.assertEqual(tuple(record['entity'] for record in manifest['records']), RECORDS)
            for record in manifest['records']:
                with self.subTest(record=record['entity']):
                    self.assertTrue(record['source_complete'], record.get('source_failure'))
                    self.assertEqual(record['source_status'], 0)
                    source = (output / record['source']).read_text()
                    if record.get('source_language') == 'arkts':
                        source = source.replace('import lazy ', 'import ')
                    checked = subprocess.run(['node', '--check', '--input-type=module'],
                                             input=source, text=True, capture_output=True, timeout=30)
                    self.assertEqual(checked.returncode, 0, checked.stderr)


if __name__ == '__main__':
    unittest.main()
