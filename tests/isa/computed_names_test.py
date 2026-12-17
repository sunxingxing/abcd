#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""V10 private computed own definitions: source, order, identity and oracle."""
import sdk_tools
import json, subprocess, sys, tempfile, unittest
from pathlib import Path
from isa_paths import build_dir, tool
sys.dont_write_bytecode=True
ROOT=Path(__file__).resolve().parents[2];sys.path.insert(0,str(ROOT/'tests/support/isa'))
from oracle_evidence import sha,record_node
BUILD = build_dir();FIX=ROOT/'tests/fixtures/isa/computed_names'
class Names(unittest.TestCase):
 def test_sources(self):
  manifest=json.loads((FIX/'manifest.json').read_text())
  with tempfile.TemporaryDirectory() as d:
   root=Path(d)
   for i,e in enumerate(manifest['fixtures']):
    with self.subTest(fixture=e['path']):
     abc=ROOT/e['path'];source=ROOT/e['source'];self.assertEqual(sha(abc),e['sha256']);self.assertEqual(sha(source),e['source_sha256'])
     out=root/str(i);subprocess.run([tool(BUILD, "abcd"),abc,out,'--value-source','--language-source'],check=True,capture_output=True)
     record=json.loads((out/'manifest.json').read_text())['records'][-1];self.assertEqual(record['source_status'],0,record)
     emitted=out/record['source'];subprocess.run(['node','--check',emitted],check=True,capture_output=True)
     observed=json.loads(subprocess.check_output(['node',ROOT/'tests/integration/computed_names.mjs',source,emitted],text=True))
     record_node(abc,out,source,__file__,observed['cases'],tool(BUILD, "abcd"),exclusions=observed['exclusions'],dependencies=[ROOT/'tests/integration/computed_names.mjs'])
 @sdk_tools.requires(sdk_tools.COMPILER)
 def test_scale(self):
  manifest=json.loads((FIX/'manifest.json').read_text())
  with tempfile.TemporaryDirectory() as d:
   root=Path(d)
   for n in (200,201,400,800):
    source=root/(str(n)+'.js');abc=source.with_suffix('.abc')
    source.write_text('export function make(k,trace){return {[k + '+json.dumps('s'*n)+']: function(){return 17;}};}')
    subprocess.run([sdk_tools.COMPILER,'--module','--merge-abc','--extension=js','--record-name=scaleNames','--output='+str(abc),source],check=True,capture_output=True)
    out=root/(str(n)+'-out');subprocess.run([tool(BUILD, "abcd"),abc,out,'--value-source','--language-source'],check=True,capture_output=True)
    record=json.loads((out/'manifest.json').read_text())['records'][-1];self.assertEqual(record['source_status'],0,record)
    subprocess.run(['node','--check',out/record['source']],check=True,capture_output=True)
    subprocess.run(['node',ROOT/'tests/integration/computed_names.mjs',source,out/record['source']],check=True,capture_output=True)
if __name__=='__main__':sdk_tools.main()
