#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""object-literal method shorthand (CREATEOBJECTWITHBUFFER METHOD entries), with a Node oracle."""
import json,subprocess,sys,tempfile,unittest
from pathlib import Path
from isa_paths import build_dir, tool
sys.dont_write_bytecode=True
ROOT=Path(__file__).resolve().parents[2];sys.path.insert(0,str(ROOT/'tests/support/isa'))
from oracle_evidence import sha,record_node
BUILD = build_dir();FIX=ROOT/'tests/fixtures/isa/object_methods'
HARNESS=ROOT/'tests/integration/object_methods.mjs'
class ObjectMethods(unittest.TestCase):
 def test_sources(self):
  manifest=json.loads((FIX/'manifest.json').read_text())
  with tempfile.TemporaryDirectory() as d:
   root=Path(d)
   for i,e in enumerate(manifest['fixtures']):
    abc=ROOT/e['path'];source=ROOT/e['source'];self.assertEqual(sha(abc),e['sha256']);self.assertEqual(sha(source),e['source_sha256'])
    out=root/str(i);subprocess.run([tool(BUILD, "abcd"),abc,out,'--value-source','--language-source'],check=True,capture_output=True)
    record=json.loads((out/'manifest.json').read_text())['records'][-1];self.assertEqual(record['source_status'],0,record)
    emitted=out/record['source'];text=emitted.read_text()
    subprocess.run(['node','--check',emitted],check=True,capture_output=True)
    self.assertIn('onResult(',text);self.assertIn('async fetch(',text);self.assertIn('*range(',text)
    observed=json.loads(subprocess.check_output(['node',HARNESS,source,emitted],text=True))
    self.assertGreaterEqual(observed['cases'],9)
    record_node(abc,out,source,__file__,observed['cases'],tool(BUILD, "abcd"),dependencies=[HARNESS])
if __name__=='__main__':unittest.main()
