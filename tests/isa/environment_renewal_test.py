#!/usr/bin/env python3
"""Certified lexical resets, carried closure semantics, and unsupported headers."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tests/support/isa'))
from oracle_evidence import sha, record_node
BUILD = ROOT / 'build/regression'
FIX = ROOT / 'tests/fixtures/isa/environment_renewal'
HARNESS = ROOT / 'tests/integration/environment_renewal.mjs'
CARRY_HARNESS = ROOT / 'tests/integration/environment_renewal_carry.mjs'
LATE_HARNESS = ROOT / 'tests/integration/environment_renewal_late.mjs'

class EnvironmentRenewal(unittest.TestCase):
 def test_sources(self):
  manifest = json.loads((FIX / 'manifest.json').read_text())
  with tempfile.TemporaryDirectory() as temporary:
   for i, fixture in enumerate(manifest['fixtures']):
    with self.subTest(kind=fixture['kind']):
     abc, source = ROOT / fixture['path'], ROOT / fixture['source']
     self.assertEqual(sha(abc), fixture['sha256'])
     self.assertEqual(sha(source), fixture['source_sha256'])
     out = Path(temporary) / str(i)
     subprocess.run([BUILD / 'abc_structure', abc, out, '--value-source'], check=True, capture_output=True)
     record = json.loads((out / 'manifest.json').read_text())['records'][-1]
     writable = fixture['kind'] in ('writable-capture', 'writable-update')
     late = fixture['kind'] == 'late-capture'
     if fixture['kind'] == 'header':
      self.assertEqual(record['source_status'], 3, record)
      failure = record['source_failure']
      for cause in ({'domain':'abcd::source::FunctionTreeError','value':2},
                    {'domain':'abcd::source::TreeObligation','value':11}):
       self.assertIn(cause, failure['causes'])
      self.assertEqual(failure['tree']['location']['method'], failure['method'])
      self.assertNotIn('source', record)
      continue
     self.assertEqual(record['source_status'], 0, record)
     self.assertTrue(record['source_complete'], record)
     emitted = out / record['source']
     if not writable and not late:
      self.assertNotIn('({});', emitted.read_text())
     subprocess.run(['node', '--check', emitted], check=True, capture_output=True)
     if writable:
      harness, inputs = CARRY_HARNESS, [fixture['kind'], emitted]
     elif late:
      harness, inputs = LATE_HARNESS, [source, emitted]
     else:
      harness, inputs = HARNESS, [source, emitted, fixture['kind']]
     observed = json.loads(subprocess.check_output(['node', harness, *inputs], text=True))
     self.assertGreaterEqual(observed['cases'], 20)
     if writable:
      self.assertEqual(observed['mutantsDetected'], 2 if fixture['kind'] == 'writable-update' else 1)
     record_node(abc, out, source, __file__, observed['cases'], BUILD / 'abc_structure', dependencies=[harness])

if __name__ == '__main__': unittest.main()
