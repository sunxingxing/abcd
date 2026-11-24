#!/usr/bin/env python3
"""Bounded regressions for super on retained receivers in real class bodies.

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
RECORDS = (4507795, 4519528, 4539206, 4542884, 4563000, 4585510, 7124704, 8249857)
INPUT_SHA256 = 'd22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242'


class LexicalSuper(unittest.TestCase):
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
            self.assertEqual(sorted(r['entity'] for r in manifest['records']), list(RECORDS))
            for record in manifest['records']:
                with self.subTest(record=record['entity']):
                    self.assertTrue(record['source_complete'], record.get('source_failure'))
                    self.assertEqual(record['source_status'], 0)
                    source = (output / record['source']).read_text()
                    if record.get('source_language') == 'arkts':
                        # Node checks the JavaScript grammar of the emitted body.
                        # Ark's lazy-import modifier belongs to the SDK check.
                        source = source.replace('import lazy ', 'import ')
                    checked = subprocess.run(['node', '--check', '--input-type=module'],
                                             input=source, text=True, capture_output=True, timeout=30)
                    self.assertEqual(checked.returncode, 0, checked.stderr)


if __name__ == '__main__':
    unittest.main()
