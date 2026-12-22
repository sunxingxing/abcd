#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Native nested iterator completion routes, with independent Node evidence."""
import hashlib
import json
import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import zlib
from isa_paths import build_dir, tool
sys.dont_write_bytecode = True
ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'tests/support/isa'))
from oracle_evidence import sha, record_node
BUILD = build_dir()
ENGINE=Path(os.environ.get('ABCD_SOURCE_TOOL', tool(BUILD, "abcd")))
FIX=ROOT/'tests/fixtures/isa/completion_ports'
HARNESS=ROOT/'tests/integration/completion_ports.mjs'

class CompletionPorts(unittest.TestCase):
 def test_mixed_terminal_guard(self):
  raw=(FIX/'terminal_close_return-O0.abc').read_bytes()
  # SDK API18 O0. Let the body condition also reach the same terminal
  # guard and Return value while the iterator is still open.
  original=bytes.fromhex('fb14129bdd006004')
  modified=bytes.fromhex('fb14129b86006004')
  self.assertEqual(raw.count(original),1)
  branch=raw.index(original)+3
  self.assertEqual(raw[branch+0x86:branch+0x86+9],bytes.fromhex('622a00000061146115'))
  self.assertEqual(int.from_bytes(raw[8:12],'little'),zlib.adler32(raw[12:]))
  patched=raw.replace(original,modified)
  patched=patched[:8]+zlib.adler32(patched[12:]).to_bytes(4,'little')+patched[12:]
  with tempfile.TemporaryDirectory() as temporary:
   mutant=Path(temporary)/'mixed-guard.abc'
   mutant.write_bytes(patched)
   out=Path(temporary)/'output'
   subprocess.run([ENGINE,mutant,out,'--debug-artifacts','--workers','8'],check=True,capture_output=True)
   result=json.loads((out/'manifest.json').read_text())['records'][-1]
   self.check_physical_replay(out,result,'mixed')

 def check_physical_replay(self,out,record,mode,source=None):
  self.assertEqual(record['source_status'],5,record)
  self.assertTrue(record['source_approximate'])
  self.assertFalse(record['source_complete'])
  self.assertNotIn('source',record)
  self.assertFalse(record.get('source_omitted_members'))
  emitted=out/record['approximate_source']
  self.assertIn('APPROXIMATE: raw iterator access',emitted.read_text(encoding='utf-8'))
  subprocess.run(['node',HARNESS.with_name('physical_iterator_ports.mjs'),
                  emitted,mode,*([source] if source else [])],check=True)

 def test_sources(self):
  manifest=json.loads((FIX/'manifest.json').read_text())
  with tempfile.TemporaryDirectory() as temporary:
   for i,fixture in enumerate(manifest['fixtures']):
    abc,source=ROOT/fixture['path'],ROOT/fixture['source']
    self.assertEqual(sha(abc),fixture['sha256'])
    self.assertEqual(sha(source),fixture['source_sha256'])
    out=Path(temporary)/str(i)
    subprocess.run([ENGINE,abc,out,'--debug-artifacts','--workers','8'],check=True,capture_output=True)
    manifest_out=json.loads((out/'manifest.json').read_text())
    self.assertEqual(manifest_out['source_contract'],'language_source_v10')
    record=manifest_out['records'][-1]
    if fixture.get('physical_replay'):
     self.check_physical_replay(out,record,source.stem,source)
     continue
    if 'refusal' in fixture:
     self.assertEqual(record['source_status'],3,record)
     self.assertIn(fixture['refusal'],record['source_failure']['causes'],fixture['path'])
     self.assertNotIn('source',record)
     continue
    self.assertEqual(record['source_status'],0,record)
    emitted=out/record['source']
    text=emitted.read_text()
    self.assertNotRegex(text, r'\.\s*return\s*\(')
    self.assertIn(' of ', text)
    if fixture.get('ark_qualified_cleanup'):
     self.assertEqual(record['source_language'], 'arkts')
     self.assert_qualified_cleanup(text)
     continue
    executable = emitted
    if fixture.get('ark_recompile'):
     self.assertEqual(record['source_language'], 'arkts')
     # Exercise the JS syntax on both sides. Ark close behavior is checked
     # with the pinned compiler and runtime, which execute a different model.
     executable = out/'node-source.mjs'
     executable.write_text(text)
    subprocess.run(['node','--check',executable],check=True,capture_output=True)
    if fixture.get('ark_reanchored_cleanup'):
     oracle=HARNESS.with_name('reanchored_close_cleanup.mjs')
     subprocess.run(['node',oracle,executable],check=True)
     continue
    if fixture.get('ark_terminal_reentry_trace_sha256'):
     oracle=HARNESS.with_name('terminal_close_reentry.mjs')
     observed=subprocess.check_output(['node',oracle,executable]).strip()
     self.assertEqual(hashlib.sha256(observed).hexdigest(),fixture['ark_terminal_reentry_trace_sha256'])
     continue
    snapshot=fixture.get('closed_throw_snapshot_sha256')
    relay=fixture.get('relay_closed_gate_sha256')
    if snapshot or relay:
     oracle=HARNESS.with_name('relay_closed_gate.mjs' if relay else 'closed_throw_snapshots.mjs')
     observed=subprocess.check_output(['node',oracle,executable]).strip()
     self.assertEqual(hashlib.sha256(observed).hexdigest(),snapshot or relay,fixture['path'])
     record_node(abc,out,source,__file__,len(json.loads(observed)),ENGINE,
                 dependencies=[oracle,oracle.with_suffix('.js')] if relay else [oracle])
     continue
    retained=fixture.get('retained_cleanup')
    if fixture.get('selected_close_guard'):
     oracle=HARNESS.with_name('selected_close_guard.mjs')
    else:
     oracle=HARNESS.with_name('retained_iterator_cleanup.mjs') if retained else HARNESS
    observed=json.loads(subprocess.check_output(['node',oracle,source,executable],text=True))
    self.assertGreaterEqual(observed['cases'],6 if retained else 200)
    record_node(abc,out,source,__file__,observed['cases'],ENGINE,dependencies=[oracle])
    if fixture.get('fresh_entry'):
     self.check_fresh_entry(abc,out)

   sample=os.environ.get('ABCD_COMPLETION_PORTS_CORPUS_SAMPLE')
   if sample:
    self.check_prior_closed_continuation(Path(sample),Path(temporary)/'closed-continuation')

 def assert_qualified_cleanup(self,text):
  # Ark inlines iterator close inside the protected return. A Node comparison
  # would exercise different close-error and finally priorities. Here pin the
  # default, reset and two published arms. The SDK runtime oracle checks behavior.
  selector=re.search(r'let (completion\d+) = 0;',text)
  self.assertIsNotNone(selector)
  flag=re.escape(selector[1])
  self.assertRegex(text,rf'catch \([^\n]+\) \{{\s*{flag} = 0;')
  for choice in [1,2]:
   self.assertRegex(text,rf'{flag} = {choice};\s*return ')
   self.assertRegex(text,rf'if \({flag} === {choice}\)')

 def check_prior_closed_continuation(self,abc,out):
  config=Path(os.environ['ABCD_COMPLETION_PORTS_BASELINE'])
  baseline=json.loads(config.read_text(encoding='utf-8'))
  self.assertEqual(sha(abc),baseline['sha256'])
  entity=baseline['entity']
  entities=out.with_suffix('.entities')
  entities.write_text(f'{entity}\n')
  subprocess.run([ENGINE,abc,out,'--debug-artifacts','--workers','8','--entities',entities],
                 check=True,capture_output=True)
  records=json.loads((out/'manifest.json').read_text())['records']
  self.assertEqual([record['entity'] for record in records],[entity])
  record=records[0]
  self.assertEqual(record['source_status'],0,record)
  self.assertFalse(record.get('source_omitted_members'),record)
  positions=json.loads((out/record['method_positions']).read_text())['positions']
  method=[position for position in positions if position.get('method')==baseline['method']]
  # Retain both original failed outer-close edges and the private inner
  # handler in the body that passed independent native target verification.
  outer=set(baseline['outer'])
  inner=set(baseline['inner'])
  self.assertTrue(outer and inner)
  included={position['pc'] for position in method if position.get('origin_kind')=='instruction'}
  self.assertLessEqual(outer|inner,included)

 def check_fresh_entry(self,abc,out):
  raw=abc.read_bytes()
  # SDK API18 O0. Retarget the body condition at PC 102 directly to the
  # inert prefix of the shared cleanup at PC 197 instead of the next-step
  # corridor at PC 219. This path reaches cleanup while the iterator is open.
  branch=bytes.fromhex('fb140f9b75006004')
  changed=bytes.fromhex('fb140f9b5f006004')
  self.assertEqual(raw.count(branch),1)
  self.assertEqual(int.from_bytes(raw[8:12],'little'),zlib.adler32(raw[12:]))
  patched=raw.replace(branch,changed)
  patched=patched[:8]+zlib.adler32(patched[12:]).to_bytes(4,'little')+patched[12:]
  mutant=out/'fresh-entry.abc'
  mutant.write_bytes(patched)
  exported=out/'fresh-entry'
  subprocess.run([ENGINE,mutant,exported,'--debug-artifacts','--workers','8'],check=True,capture_output=True)
  result=json.loads((exported/'manifest.json').read_text())['records'][-1]
  self.assertEqual(result['source_status'],3,result)
  self.assertNotIn('source',result)

if __name__=='__main__':unittest.main()
