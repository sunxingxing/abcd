#!/usr/bin/env python3
"""for-of bodies with nested user try statements, with a Node oracle."""
import json,os,subprocess,sys,tempfile,unittest
from pathlib import Path
sys.dont_write_bytecode=True
ROOT=Path(__file__).resolve().parents[2];sys.path.insert(0,str(ROOT/'tests/support/isa'))
from oracle_evidence import sha,record_node
BUILD=Path(os.environ.get('ABCD_ISA_BUILD', ROOT/'build/regression'))
FIX=ROOT/'tests/fixtures/isa/for_of_user_try'
HARNESS=ROOT/'tests/integration/for_of_user_try_body.mjs'
class UserTry(unittest.TestCase):
 def test_sources(self):
  manifest=json.loads((FIX/'manifest.json').read_text())
  with tempfile.TemporaryDirectory() as d:
   root=Path(d)
   for i,e in enumerate(manifest['fixtures']):
    abc=ROOT/e['path'];source=ROOT/e['source'];self.assertEqual(sha(abc),e['sha256']);self.assertEqual(sha(source),e['source_sha256'])
    out=root/str(i)
    subprocess.run([BUILD/'abc_structure',abc,out,'--debug-artifacts','--workers','8'],check=True,capture_output=True)
    record=json.loads((out/'manifest.json').read_text())['records'][-1];self.assertEqual(record['source_status'],0,record)
    emitted=out/record['source'];text=emitted.read_text()
    subprocess.run(['node','--check',emitted],check=True,capture_output=True)
    self.assertIn('try',text)
    observed=json.loads(subprocess.check_output(['node',HARNESS,source,emitted],text=True))
    self.assertGreaterEqual(observed['cases'],60)
    record_node(abc,out,source,__file__,observed['cases'],BUILD/'abc_structure',dependencies=[HARNESS])
if __name__=='__main__':unittest.main()
