#!/usr/bin/env python3
"""array destructuring patterns (certified GETITERATOR protocol folding), with a Node oracle."""
import json,os,subprocess,sys,tempfile,unittest
from pathlib import Path
sys.dont_write_bytecode=True
ROOT=Path(__file__).resolve().parents[2];sys.path.insert(0,str(ROOT/'tests/support/isa'))
from oracle_evidence import sha,record_node
ABC_STRUCTURE=Path(os.environ.get('ABCD_STRUCTURE',ROOT/'build/regression'/'abc_structure'))
FIX=ROOT/'tests/fixtures/isa/array_patterns'
HARNESS=ROOT/'tests/integration/array_patterns.mjs'
LOOP_HARNESS=ROOT/'tests/integration/array_pattern_iterator_loop.mjs'
CAPTURE_HARNESS=ROOT/'tests/integration/array_pattern_captured.mjs'
PARAMETER_HARNESS=ROOT/'tests/integration/array_pattern_parameters.mjs'
class ArrayPatterns(unittest.TestCase):
 def test_sources(self):
  manifest=json.loads((FIX/'manifest.json').read_text())
  with tempfile.TemporaryDirectory() as d:
   root=Path(d)
   for i,e in enumerate(manifest['fixtures']):
    abc=ROOT/e['path'];source=ROOT/e['source'];self.assertEqual(sha(abc),e['sha256']);self.assertEqual(sha(source),e['source_sha256'])
    out=root/str(i);subprocess.run([ABC_STRUCTURE,abc,out,'--value-source','--language-source','--debug-artifacts'],check=True,capture_output=True)
    record=json.loads((out/'manifest.json').read_text())['records'][-1];self.assertEqual(record['source_status'],0,record)
    emitted=out/record['source'];text=emitted.read_text()
    subprocess.run(['node','--check',emitted],check=True,capture_output=True)
    self.assertIn('const [',text);self.assertIn('$discardedElement1_',text);self.assertNotIn('Symbol.iterator',text)
    self.assertIn('{ let $discardedElement1_',text);self.assertNotIn(', ,',text)
    observed=json.loads(subprocess.check_output(['node',HARNESS,source,emitted],text=True))
    self.assertGreaterEqual(observed['cases'],139)
    record_node(abc,out,source,__file__,observed['cases'],ABC_STRUCTURE,dependencies=[HARNESS])

 def test_optimized_iterator_loop(self):
  manifest=json.loads((FIX/'manifest.json').read_text())
  self.check_iterator_loop(manifest['optimized_loop'], 1152)

 def test_async_iterator_loop(self):
  manifest=json.loads((FIX/'manifest.json').read_text())
  for fixture in manifest['async_loop']:
   with self.subTest(fixture=fixture['path']):
    self.check_iterator_loop(fixture, 1344, '--async')

 def test_projected_iterator_loop(self):
  manifest=json.loads((FIX/'manifest.json').read_text())
  for fixture in manifest['projected_loop']:
   with self.subTest(fixture=fixture['path']):
    self.check_iterator_loop(fixture, 1728, '--projected')

 def test_captured_targets(self):
  fixture=json.loads((FIX/'manifest.json').read_text())['captured']
  abc,source=(ROOT/fixture[key] for key in ('path','source'))
  self.assertEqual(sha(abc),fixture['sha256'])
  self.assertEqual(sha(source),fixture['source_sha256'])
  with tempfile.TemporaryDirectory() as directory:
   out=Path(directory)/'recovered'
   subprocess.run([ABC_STRUCTURE,abc,out,'--debug-artifacts'],check=True,capture_output=True)
   record=json.loads((out/'manifest.json').read_text())['records'][-1]
   self.assertEqual(record['source_status'],0,record)
   emitted=out/record['source']
   subprocess.run(['node','--check',emitted],check=True,capture_output=True)
   observed=json.loads(subprocess.check_output(['node',CAPTURE_HARNESS,source,emitted],text=True))
   self.assertEqual(observed['cases'],98)
   record_node(abc,out,source,__file__,observed['cases'],ABC_STRUCTURE,dependencies=[CAPTURE_HARNESS])

 def test_parameter_targets(self):
  for fixture in json.loads((FIX/'manifest.json').read_text())['parameters']:
   with self.subTest(fixture=fixture['path']), tempfile.TemporaryDirectory() as directory:
    abc,source=(ROOT/fixture[key] for key in ('path','source'))
    self.assertEqual(sha(abc),fixture['sha256'])
    self.assertEqual(sha(source),fixture['source_sha256'])
    out=Path(directory)/'recovered'
    subprocess.run([ABC_STRUCTURE,abc,out,'--debug-artifacts'],check=True,capture_output=True)
    record=json.loads((out/'manifest.json').read_text())['records'][-1]
    self.assertEqual(record['source_status'],0,record)
    emitted=out/record['source']
    subprocess.run(['node','--check',emitted],check=True,capture_output=True)
    observed=json.loads(subprocess.check_output(['node',PARAMETER_HARNESS,source,emitted],text=True))
    self.assertEqual(observed['cases'],180)
    record_node(abc,out,source,__file__,observed['cases'],ABC_STRUCTURE,dependencies=[PARAMETER_HARNESS])

 def check_iterator_loop(self, fixture, cases, *options):
  abc,source=(ROOT/fixture[key] for key in ('path','source'))
  self.assertEqual(sha(abc),fixture['sha256'])
  self.assertEqual(sha(source),fixture['source_sha256'])
  with tempfile.TemporaryDirectory() as directory:
   out=Path(directory)/'recovered'
   subprocess.run([ABC_STRUCTURE,abc,out,'--value-source','--language-source','--debug-artifacts'],check=True,capture_output=True)
   record=json.loads((out/'manifest.json').read_text())['records'][-1]
   self.assertEqual(record['source_status'],0,record)
   emitted=out/record['source']
   subprocess.run(['node','--check',emitted],check=True,capture_output=True)
   self.assertIn('for (',emitted.read_text())
   self.assertIn('] = ',emitted.read_text())
   observed=json.loads(subprocess.check_output(['node',LOOP_HARNESS,source,emitted,*options],text=True))
   self.assertEqual(observed['cases'],cases)
   record_node(abc,out,source,__file__,observed['cases'],ABC_STRUCTURE,dependencies=[LOOP_HARNESS])
if __name__=='__main__':unittest.main()
