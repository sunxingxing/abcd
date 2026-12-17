#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""SDK emitter boundaries and native source checks for recovered class keys."""
import sdk_tools
import json,subprocess,sys,tempfile,unittest
from pathlib import Path
from isa_paths import build_dir, tool
sys.dont_write_bytecode=True
ROOT=Path(__file__).resolve().parents[2];sys.path.insert(0,str(ROOT/'tests/support/isa'))
from oracle_evidence import sha
BUILD = build_dir();FIX=ROOT/'tests/fixtures/isa/misc_evidence'
class Evidence(unittest.TestCase):
 @sdk_tools.requires(sdk_tools.COMPILER, sdk_tools.DISASM)
 def test_emitters(self):
  manifest=json.loads((FIX/'manifest.json').read_text())
  with tempfile.TemporaryDirectory() as d:
   root=Path(d)
   for i,e in enumerate(manifest['fixtures']):
    with self.subTest(fixture=e['path']):
     abc=ROOT/e['path'];self.assertEqual(sha(abc),e['sha256']);self.assertEqual(sha(ROOT/e['source']),e['source_sha256'])
     command=sdk_tools.compile_command(sdk_tools.COMPILER, e['command'], root / 'check.abc')
     subprocess.run(command,cwd=ROOT,check=True,capture_output=True);self.assertEqual(sha(root/'check.abc'),e['sha256'])
     subprocess.run([sdk_tools.DISASM,abc,root/'check.pa'],check=True,capture_output=True)
     rows=[json.loads(line) for line in subprocess.check_output([tool(BUILD, "isa_coverage_probe"),abc],text=True,stderr=subprocess.DEVNULL).splitlines()];self.assertEqual(set(e['opcodes']),{r['encoding']['opcode'] for r in rows if r['type']=='instruction'})
     out=root/str(i);subprocess.run([tool(BUILD, "abcd"),abc,out,'--value-source','--language-source'],check=True,capture_output=True)
     record=json.loads((out/'manifest.json').read_text())['records'][-1];self.assertEqual(record['source_status'],e['source_status']);self.assertEqual(record.get('source_failure',{}).get('causes',[]),e['causes'])
 def test_computed_class_key_source(self):
  with tempfile.TemporaryDirectory() as directory:
   for optimization in ['default', 'O0', 'O1']:
    with self.subTest(optimization=optimization):
     out=Path(directory)/optimization
     subprocess.run([tool(BUILD, "abcd"),FIX/f'property_key-{optimization}.abc',out,
                     '--value-source','--language-source'],check=True,capture_output=True)
     record=json.loads((out/'manifest.json').read_text())['records'][-1]
     self.assertTrue(record['source_complete'])
     subprocess.run(['node','--input-type=module','-e',r"""
import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
const [source, oracle] = await Promise.all(process.argv.slice(1).map(async file =>
  (await import(`data:text/javascript;base64,${await readFile(file, 'base64')}`)).make));
const stop = {};
function describe(make, value) {
  const hints = [];
  const C = make({[Symbol.toPrimitive](hint) {hints.push(hint); return value;}});
  const key = typeof value === 'symbol' ? value : String(value);
  const descriptor = Object.getOwnPropertyDescriptor(C.prototype, key);
  assert.deepEqual(hints, ['string']);
  assert.throws(() => make({[Symbol.toPrimitive]() {throw stop;}}), error => error === stop);
  return [C.name, Reflect.ownKeys(C.prototype), descriptor.value.name,
    descriptor.value.call(new C()), descriptor.writable, descriptor.enumerable, descriptor.configurable];
}
for (const value of ['method', 'constructor', '__proto__', 3, Symbol('key')]) {
  assert.deepEqual(describe(source, value), describe(oracle, value));
}
""",out/record['source'],FIX/'property_key.js'],check=True)
 def test_standard_side_boundaries(self):
  # These distinguish native JS behavior only, never execute or attest Ark.
  subprocess.run(['node','--input-type=module','-e',r"""
import assert from 'node:assert/strict';
const trace=[];const token={};const promise=import({toString(){trace.push('coerce');throw token;}});
trace.push('after');await promise.catch(e=>{assert.equal(e,token);trace.push('reject');});
assert.deepEqual(trace,['coerce','after','reject']);
const saved=Symbol;try{globalThis.Symbol=function Replacement(){};assert.notEqual(Symbol,saved);}finally{globalThis.Symbol=saved;}
const key=7;assert.equal(typeof ({[key]:function(){}})[7].name,'string');
const reads=[];const invalid={ [Symbol.iterator]:{get next(){reads.push('next');return ()=>({done:true});}} };
assert.throws(()=>{const [x]=invalid;},TypeError);assert.deepEqual(reads,[]);
"""],check=True,capture_output=True)
if __name__=='__main__':sdk_tools.main()
