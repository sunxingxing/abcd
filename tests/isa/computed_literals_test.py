#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Object literals with computed and index keys."""
import sdk_tools
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from isa_paths import build_dir, tool
sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tests/support/isa'))
from oracle_evidence import sha, record_node
STRUCTURE = Path(os.environ.get('ABCD_COMPUTED_LITERALS_STRUCTURE', tool(build_dir(), "abcd")))
FIX = ROOT / 'tests/fixtures/isa/computed_literals'
HARNESS = ROOT / 'tests/integration/computed_literals.mjs'

class ComputedLiterals(unittest.TestCase):
 @sdk_tools.requires(sdk_tools.PINNED_COMPILER)
 def test_sources(self):
  manifest = json.loads((FIX / 'manifest.json').read_text())
  with tempfile.TemporaryDirectory() as temporary:
   for i, fixture in enumerate(manifest['fixtures']):
    abc, source = ROOT / fixture['path'], ROOT / fixture['source']
    self.assertEqual(sha(abc), fixture['sha256'])
    self.assertEqual(sha(source), fixture['source_sha256'])
    out = Path(temporary) / str(i)
    subprocess.run([STRUCTURE, abc, out, '--value-source'], check=True, capture_output=True)
    record = json.loads((out / 'manifest.json').read_text())['records'][-1]
    self.assertEqual(record['source_status'], 0, record)
    emitted = out / record['source']
    if fixture.get('ark_key_order'):
     self.assertEqual(record['source_language'], 'arkts')
     self.assertEqual(emitted.suffix, '.ets')
     self.assertNotIn('host_operations', record)
     self.assertEqual(sha(sdk_tools.PINNED_COMPILER), manifest['compiler_sha256'])
     for level in ('0', '1', '2'):
      regenerated = Path(temporary) / f'roundtrip-{i}-{level}.abc'
      assembly = subprocess.check_output([sdk_tools.PINNED_COMPILER, '--module', '--merge-abc',
          '--extension=ts', '--target-api-version=18', '--record-name=keys',
          f'--opt-level={level}', f'--output={regenerated}', '--dump-assembly', emitted], text=True)
      for name in ('direct', 'call', 'caught'):
       body = assembly.partition(f'keys.#*#{name}(')[2].split('\n}', 1)[0]
       self.assertRegex(body, r'(?ms)ldobjbyname[^\n]*, key$.*?ldobjbyname[^\n]*, value$'
                              r'.*?callruntime\.definefieldbyvalue')
     continue
    subprocess.run(['node', '--check', emitted], check=True, capture_output=True)
    observed = json.loads(subprocess.check_output(['node', HARNESS, source, emitted], text=True))
    self.assertGreaterEqual(observed['cases'], 4)
    record_node(abc, out, source, __file__, observed['cases'], STRUCTURE, dependencies=[HARNESS])

if __name__ == '__main__': sdk_tools.main()
