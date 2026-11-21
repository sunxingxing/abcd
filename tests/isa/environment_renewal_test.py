#!/usr/bin/env python3
"""Certified body reset and typed refusals for observed carried cells."""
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
     if fixture['kind'] in ('header', 'late-capture') or (writable and record['source_status'] != 0):
      self.assertEqual(record['source_status'], 3, record)
      failure = record['source_failure']
      for cause in ({'domain':'abcd::source::PhasedMethodError','value':2},
                    {'domain':'abcd::analysis::EnvironmentFlowError','value':4},
                    {'domain':'abcd::analysis::EnvironmentRenewalError','value':11}):
       self.assertIn(cause, failure['causes'])
      self.assertIn('pc', failure)
      self.assertNotIn('source', record)
      if writable:
       self.assertEqual(failure['method'], fixture['method'])
       self.assertEqual(failure['pc'], fixture['pc'])
       observed = json.loads(subprocess.check_output(['node', CARRY_HARNESS, fixture['kind']], text=True))
       expected_mutants = 2 if fixture['kind'] == 'writable-update' else 1
       self.assertEqual(observed, {'cases': 0, 'mutantsDetected': expected_mutants})
      continue
     self.assertEqual(record['source_status'], 0, record)
     self.assertTrue(record['source_complete'], record)
     emitted = out / record['source']
     if not writable:
      self.assertNotIn('({});', emitted.read_text())
     subprocess.run(['node', '--check', emitted], check=True, capture_output=True)
     harness = CARRY_HARNESS if writable else HARNESS
     inputs = [fixture['kind'], emitted] if writable else [source, emitted, fixture['kind']]
     observed = json.loads(subprocess.check_output(['node', harness, *inputs], text=True))
     self.assertGreaterEqual(observed['cases'], 20)
     record_node(abc, out, source, __file__, observed['cases'], BUILD / 'abc_structure', dependencies=[harness])

if __name__ == '__main__': unittest.main()
