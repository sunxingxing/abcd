#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Runtime throw meanings and exact current recovery boundaries, not fake support."""
import json,subprocess,sys,tempfile,unittest
from pathlib import Path
from isa_paths import build_dir, tool
sys.dont_write_bytecode=True
ROOT=Path(__file__).resolve().parents[2];sys.path.insert(0,str(ROOT/'tests/support/isa'))
from oracle_evidence import sha,record_node
BUILD = build_dir();FIX=ROOT/'tests/fixtures/isa/throws'
SDK=Path('/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony');DISASM=SDK/'toolchains/ark_disasm'
class Throws(unittest.TestCase):
 def test_emission_and_recovery(self):
  registry=json.loads((FIX/'manifest.json').read_text())
  with tempfile.TemporaryDirectory() as d:
   root=Path(d)
   for i,e in enumerate(registry['fixtures']):
    with self.subTest(fixture=e['path']):
     abc=FIX/e['path'];source=FIX/e['source'];self.assertEqual(sha(abc),e['sha256']);self.assertEqual(sha(source),e['source_sha256'])
     cmd=[('--output='+str(root/'check.abc')) if x.startswith('--output=') else x for x in e['command']];subprocess.run(cmd,check=True,cwd=ROOT,capture_output=True);self.assertEqual(sha(root/'check.abc'),e['sha256']);subprocess.run([DISASM,abc,root/'out.pa'],check=True,capture_output=True)
     text=(root/'out.pa').read_text()
     if source.stem=='delegate':self.assertIn('throw.notexists',text)
     if source.stem=='const':self.assertIn('throw.constassignment',text)
     if source.stem=='delete_super':self.assertNotIn('throw.deletesuperproperty',text);self.assertIn('delobjprop',text)
     out=root/str(i);subprocess.run([tool(BUILD, "abcd"),abc,out,'--value-source','--language-source'],check=True,capture_output=True);record=next(r for r in json.loads((out/'manifest.json').read_text())['records'] if r.get('source_status')!=2)
     if source.stem=='delegate':
      # yield* to an iterator without throw() reaches THROW_NOTEXISTS.
      self.assertEqual(record['source_status'],0,record);emitted=out/record['source'];subprocess.run(['node','--check',emitted],check=True,capture_output=True)
      subprocess.run(['node','--input-type=module','-e',r'''
import assert from 'node:assert/strict';const a=await import(process.argv[1]),b=await import(process.argv[2]);let cases=0;
const run=(m,mode,plan)=>{const log=[];const it={[Symbol.iterator](){return this;},n:0,next(v){log.push('next:'+v);return {value:++this.n,done:this.n>3};}};
 if(mode!=='no-return')it.return=v=>{log.push('return:'+v);return {done:true,value:'r'};};if(mode==='throw')it.throw=v=>{log.push('throw:'+v);return {done:true,value:'t'};};
 const g=m.delegate(it);const out=[];for(const [k,v] of plan){try{const r=g[k](v);out.push([r.value,r.done]);}catch(e){out.push(['throw',e.constructor.name]);}}return [out,log];};
for(const mode of ['throw','no-throw','no-return'])for(const plan of [[['next'],['throw',1],['next']],[['next'],['next'],['next'],['next']],[['next'],['return',2]]]){assert.deepEqual(run(b,mode,plan),run(a,mode,plan));cases++;}
console.log(cases);''',source.as_uri(),emitted.as_uri()],check=True,capture_output=True)
      record_node(abc,out,source,__file__,9,tool(BUILD, "abcd"));continue
     if source.stem=='const':
      # Since 2026-10-24 THROW_CONSTASSIGNMENT is an intrinsic TypeError: the
      # right-hand side runs, then a realm TypeError is thrown.
      self.assertEqual(record['source_status'],0,record);emitted=out/record['source'];subprocess.run(['node','--check',emitted],check=True,capture_output=True)
      subprocess.run(['node','--input-type=module','-e',r"""
import assert from 'node:assert/strict';const a=await import(process.argv[1]),b=await import(process.argv[2]);
const run=(m,rhs)=>{const log=[];try{m.assign(()=>{log.push('rhs');return rhs();});return ['ok',log];}catch(e){return [e.constructor.name,e instanceof TypeError,log];}};
for(const rhs of [()=>1,()=>{throw new RangeError('r');}])assert.deepEqual(run(b,rhs),run(a,rhs));""",source.as_uri(),emitted.as_uri()],check=True,capture_output=True)
      record_node(abc,out,source,__file__,2,tool(BUILD, "abcd"));continue
     if source.stem=='tdz':
      self.assertEqual(record['source_status'],0,record);emitted=out/record['source']
      subprocess.run(['node','--input-type=module','-e',r"""
import assert from 'node:assert/strict';
const original = await import(process.argv[1]), recovered = await import(process.argv[2]);
for (const module of [original, recovered]) {
  assert.equal(module.tdz(false), 3);
  assert.throws(() => module.tdz(true), ReferenceError);
}
""",source.as_uri(),emitted.as_uri()],check=True,capture_output=True)
      record_node(abc,out,source,__file__,2,tool(BUILD, "abcd"));continue
     if source.stem=='super_errors':
      self.assertEqual(record['source_status'],0,record)
      emitted=out/record['source']
      subprocess.run(['node','--input-type=module','-e',r"""
import assert from 'node:assert/strict';
for (const path of process.argv.slice(1)) {
  const {Twice, Missing} = await import(path);
  for (const Constructor of [Twice, Missing]) {
    assert.equal(typeof Constructor, 'function');
    assert.throws(() => new Constructor(), ReferenceError);
  }
}
""",source.as_uri(),emitted.as_uri()],check=True,capture_output=True)
      record_node(abc,out,source,__file__,2,tool(BUILD, "abcd"));continue
     if source.stem not in ['super','delete_super']:
      self.assertNotEqual(record['source_status'],0,record);self.assertTrue(record.get('source_failure'),record);continue
     # Default builds complete since 2026-10-23 (copy-separated module guards
     # and sta/lda rethrow handlers); they take the same checks as O0.
     self.assertEqual(record['source_status'],0,record);emitted=out/record['source'];subprocess.run(['node','--check',emitted],check=True,capture_output=True)
     if source.stem=='delete_super':
      # The two observations MUST differ. The SDK lowers delete-super as
      # delete-this; no Node oracle attests the source to that bytecode.
      cmd=['node','--input-type=module','-e',"import assert from 'node:assert/strict';const a=await import(process.argv[1]),b=await import(process.argv[2]);assert.throws(()=>new a.C().method(),ReferenceError);const x=new b.C();x.x=1;assert.equal(x.method(),true);assert.equal(Object.hasOwn(x,'x'),false);",source.as_uri(),emitted.as_uri()];subprocess.run(cmd,check=True,capture_output=True)
     else:
      subprocess.run(['node','--input-type=module','-e',"import assert from 'node:assert/strict';const a=await import(process.argv[1]),b=await import(process.argv[2]);for(const v of [undefined,null,0,1,'x',{}]){const x=new a.C(v),y=new b.C(v);assert.equal(x.value,y.value);assert.equal(x.extra,y.extra);}",source.as_uri(),emitted.as_uri()],check=True,capture_output=True);record_node(abc,out,source,__file__,6,tool(BUILD, "abcd"))
if __name__=='__main__':unittest.main()
