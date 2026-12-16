#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Synchronous generators (O0 and O1 lowering) in complete records, with a Node oracle."""
import struct,zlib,json,subprocess,sys,tempfile,unittest
from pathlib import Path
from isa_paths import build_dir, tool
sys.dont_write_bytecode=True
ROOT=Path(__file__).resolve().parents[2];sys.path.insert(0,str(ROOT/'tests/support/isa'))
from oracle_evidence import sha,record_node
BUILD = build_dir();FIX=ROOT/'tests/fixtures/isa/generators'
HARNESS=ROOT/'tests/integration/generators.mjs'
class Generators(unittest.TestCase):
 def test_done_operands(self):
  fixture=next(f for f in json.loads((FIX/'manifest.json').read_text())['fixtures']
               if Path(f['path']).name=='basic-O1.abc')
  abc=ROOT/fixture['path']
  self.assertEqual(sha(abc),fixture['sha256'])
  # Pinned O1 disassembly, second yield. Rename the done temporary to
  # a dead handler temporary, then negate the boolean proof.
  offset=0x545
  raw=bytearray(abc.read_bytes())
  self.assertEqual(raw[offset:offset+13],bytes.fromhex('03 61 03 62 02000000 61 04 b2 04 03'))
  # v5 is still live for the throw-mode comparison after resumption.
  for slot,done,opcode in [(0,False,0x03),(0,True,0x02),(5,False,0x03)]:
   raw[offset+2]=raw[offset+12]=slot
   with self.subTest(done=done,slot=slot),tempfile.TemporaryDirectory() as d:
    raw[offset]=opcode
    struct.pack_into('<I',raw,8,zlib.adler32(raw[12:]))
    path=Path(d)/'changed.abc'
    path.write_bytes(raw)
    out=Path(d)/'out'
    subprocess.run([tool(BUILD,'abcd'),path,out,'--workers','8','--debug-artifacts'],capture_output=True)
    record=json.loads((out/'manifest.json').read_text())['records'][-1]
    if slot==5:
     self.assertNotEqual(record['source_status'],0,record)
    elif done:
     self.assertNotEqual(record['source_status'],0,record)
     self.assertIn({'domain':'abcd::source::GeneratorCompletionCheck','value':10},
                   record['source_failure']['causes'])
    else:
     self.assertEqual(record["source_status"],0,record)
     subprocess.run(['node',HARNESS,ROOT/fixture['source'],out/record['source']],check=True,capture_output=True)
 def test_sources(self):
  manifest=json.loads((FIX/'manifest.json').read_text())
  with tempfile.TemporaryDirectory() as d:
   root=Path(d)
   for i,e in enumerate(manifest['fixtures']):
    abc=ROOT/e['path'];source=ROOT/e['source'];self.assertEqual(sha(abc),e['sha256']);self.assertEqual(sha(source),e['source_sha256'])
    out=root/str(i);subprocess.run([tool(BUILD, "abcd"),abc,out,'--workers','8','--value-source','--language-source'],check=True,capture_output=True)
    record=json.loads((out/'manifest.json').read_text())['records'][-1];self.assertEqual(record['source_status'],0,record)
    emitted=out/record['source'];subprocess.run(['node','--check',emitted],check=True,capture_output=True)
    observed=json.loads(subprocess.check_output(['node',HARNESS,source,emitted],text=True))
    self.assertGreater(observed["cases"],30)
    record_node(abc,out,source,__file__,observed['cases'],tool(BUILD, "abcd"),dependencies=[HARNESS])
if __name__=='__main__':unittest.main()
