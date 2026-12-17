#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Private NEWOBJAPPLY arguments and dispatch through the matching frontend."""
import sdk_tools
import json,os,subprocess,sys,tempfile,unittest
from pathlib import Path
from isa_paths import build_dir, tool
sys.dont_write_bytecode=True
ROOT=Path(__file__).resolve().parents[2];sys.path.insert(0,str(ROOT/'tests/support/isa'))
from oracle_evidence import sha,record_node
BUILD = build_dir();FIX=ROOT/'tests/fixtures/isa/construct_spread'
class Constructs(unittest.TestCase):
 @sdk_tools.requires(sdk_tools.COMPILER)
 def test_sources(self):
  registry=json.loads((FIX/'manifest.json').read_text())
  with tempfile.TemporaryDirectory() as d:
   scratch=Path(d)
   for i,e in enumerate(registry['fixtures']):
    with self.subTest(fixture=e['path']):
     abc=ROOT/e['path'];original=ROOT/e['source'];self.assertEqual(sha(abc),e['sha256']);self.assertEqual(sha(original),e['source_sha256'])
     export=scratch/str(i);subprocess.run([tool(BUILD, "abcd"),abc,export,'--value-source'],check=True,capture_output=True)
     manifest=json.loads((export/'manifest.json').read_text());record=manifest['records'][-1]
     self.assertEqual(record['source_status'],0,record)
     emitted=export/record['source']
     if e.get('ark_frontend'):
      self.assertEqual(record['source_language'],'arkts')
      self.assertEqual(emitted.suffix,'.ets')
      self.assertNotIn('host_operations',record)
      for level in ('0','1','2'):
       rebuilt=scratch/f'rebuilt-{i}-{level}.abc'
       assembly=subprocess.check_output([sdk_tools.COMPILER,'--module','--merge-abc','--extension=ts',
           '--record-name=constructSpreadRoundtrip','--target-api-version=12','--opt-level='+level,
           '--output='+str(rebuilt),'--dump-assembly',emitted],text=True)
       self.assertRegex(assembly,r'(?m)^\s+newobjapply\s')
      continue
     subprocess.run(['node','--check',emitted],check=True,capture_output=True)
     observed=json.loads(subprocess.check_output(['node',ROOT/'tests/integration/construct_spread.mjs',original,emitted],text=True))
     record_node(abc,export,original,__file__,observed['cases'],tool(BUILD, "abcd"),exclusions=['array-spread-v1'],dependencies=[ROOT/'tests/integration/construct_spread.mjs'])
 @sdk_tools.requires(sdk_tools.COMPILER)
 def test_scale(self):
  compiler=sdk_tools.COMPILER
  with tempfile.TemporaryDirectory() as d:
   root=Path(d)
   for count in (200,201,400,800):
    source=root/(str(count)+'.js');abc=source.with_suffix('.abc')
    source.write_text('export function run(xs){ return new (function C(...args){this.args=args;})('+','.join(['...xs']*count)+'); }')
    subprocess.run([compiler,'--module','--merge-abc','--extension=js','--record-name=scaleConstruct','--output='+str(abc),str(source)],check=True,capture_output=True)
    export=root/(str(count)+'-out');subprocess.run([tool(BUILD, "abcd"),abc,export,'--value-source','--language-source'],check=True,capture_output=True)
    record=json.loads((export/'manifest.json').read_text())['records'][-1];self.assertEqual(record['source_status'],0,record)
    emitted=export/record['source'];observed=json.loads(subprocess.check_output(['node',ROOT/'tests/integration/construct_spread.mjs',source,emitted],text=True));self.assertGreater(observed['cases'],0)
if __name__=='__main__':sdk_tools.main()
