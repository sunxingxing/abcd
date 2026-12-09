#!/usr/bin/env python3
"""Logical single-pass iterator activations; hashes and independent Node oracle."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from isa_paths import build_dir, tool
sys.dont_write_bytecode = True
ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'tests/support/isa'))
from oracle_evidence import sha,record_node
BUILD = build_dir()
FIX=ROOT/'tests/fixtures/isa/single_pass'
HARNESS=ROOT/'tests/integration/single_pass.mjs'
class SinglePass(unittest.TestCase):
 def test_sources(self):
  manifest=json.loads((FIX/'manifest.json').read_text())
  with tempfile.TemporaryDirectory() as temporary:
   for i,fixture in enumerate(manifest['fixtures']):
    abc,source=ROOT/fixture['path'],ROOT/fixture['source']
    self.assertEqual(sha(abc),fixture['sha256']);self.assertEqual(sha(source),fixture['source_sha256'])
    out=Path(temporary)/str(i)
    subprocess.run([tool(BUILD, "abcd"),abc,out,'--value-source'],check=True,capture_output=True)
    product=json.loads((out/'manifest.json').read_text());self.assertEqual(product['source_contract'],'language_source_v10');record=product['records'][-1]
    if 'refusal'in fixture:
     self.assertEqual(record['source_status'],3,record);self.assertIn(fixture['refusal'],record['source_failure']['causes']);self.assertNotIn('source',record)
     if 'refusal_causes'in fixture:self.assertEqual(record['source_failure']['causes'],fixture['refusal_causes'])
     continue
    self.assertEqual(record['source_status'],0,record)
    emitted=out/record['source'];text=emitted.read_text();self.assertIn(' of ',text);self.assertNotRegex(text,r'\.\s*return\s*\(')
    subprocess.run(['node','--check',emitted],check=True,capture_output=True)
    observed=json.loads(subprocess.check_output(['node',HARNESS,source,emitted],text=True));self.assertGreaterEqual(observed['cases'],600)
    print(f"{source.name}: {observed['cases']} comparisons",flush=True)
    record_node(abc,out,source,__file__,observed['cases'],tool(BUILD, "abcd"),dependencies=[HARNESS])
if __name__=='__main__':unittest.main()
