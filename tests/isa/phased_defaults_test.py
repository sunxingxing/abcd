#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Native nonthrowing parameter defaults on verified phased method inputs."""
import json, subprocess, sys, tempfile, unittest
from pathlib import Path
from isa_paths import build_dir, tool
sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tests/support/isa'))
from oracle_evidence import sha, record_node
BUILD = build_dir()
FIX = ROOT / 'tests/fixtures/isa/phased_defaults'
HARNESS = ROOT / 'tests/integration/phased_defaults.mjs'

class PhasedDefaults(unittest.TestCase):
 def test_sources(self):
  manifest = json.loads((FIX / 'manifest.json').read_text())
  with tempfile.TemporaryDirectory() as d:
   for i, entry in enumerate(manifest['fixtures']):
    with self.subTest(kind=entry['kind']):
     abc, source = ROOT / entry['path'], ROOT / entry['source']
     self.assertEqual(sha(abc), entry['sha256'])
     self.assertEqual(sha(source), entry['source_sha256'])
     out = Path(d) / str(i)
     subprocess.run([tool(BUILD, "abcd"), abc, out, '--value-source', '--language-source'], check=True, capture_output=True)
     record = json.loads((out / 'manifest.json').read_text())['records'][-1]
     if 'refusal' in entry:
      self.assertEqual(record['source_status'], 3, record)
      self.assertIn(entry['refusal'], record['source_failure']['causes'])
      self.assertNotIn('source', record)
      continue
     if entry['kind'] == 'effectful':
      # Kept in the body; `= void 0` only holds the function's length.
      self.assertEqual(record['source_status'], 0, record)
      text = (out / record['source']).read_text()
      self.assertIn('= void 0', text)
      self.assertIn('=== (void 0)', text)
      subprocess.run(['node', '--check', out / record['source']], check=True, capture_output=True)
      continue
     self.assertEqual(record['source_status'], 0, record)
     emitted = out / record['source']
     text = emitted.read_text()
     if entry['kind'] == 'rest': self.assertIn('...', text)
     elif entry['kind'] == 'scale': self.assertIn('= 0', text)
     else: self.assertIn('= 8', text)
     self.assertNotIn('=== void 0', text)
     self.assertNotIn('({});', text)
     subprocess.run(['node', '--check', emitted], check=True, capture_output=True)
     observed = json.loads(subprocess.check_output(['node', HARNESS, source, emitted, entry['kind']], text=True))
     self.assertGreaterEqual(observed['cases'], 20)
     record_node(abc, out, source, __file__, observed['cases'], tool(BUILD, "abcd"), dependencies=[HARNESS])

if __name__ == '__main__': unittest.main()
