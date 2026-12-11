// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
const [engine, compiler, build] = process.argv.slice(2);
const root = mkdtempSync(join(build, 'approximate-frames-'));
const source = `export class Fixture {
  async run(hooks, mode = "init") {
    let self = this;
    hooks.save(() => self);
    try {
      for (let item of hooks.outer) {
        hooks.save(() => item);
        for (let other of hooks.inner) {
          hooks.save(() => other);
          await hooks.work(item, other);
          if (mode === "return") return hooks.done(self);
          break;
        }
        break;
      }
    } catch (error) { hooks.error(error); }
    return hooks.finish(self);
  }
}`;
const variants = [
 ['nested',source],
 ['numeric',`export class Fixture {
  run(hooks) {
   let self=this; hooks.save(()=>self);
   try { for (let i=0;i<2;++i) {
    hooks.save(()=>i);
    for (const item of hooks.items) { hooks.work(item); break; }
   }} catch(error) { hooks.error(error); }
   return hooks.finish(self);
  }
 }`],
 ['nested-numeric',`export class Fixture {
  run(hooks) {
   let self=this; hooks.save(()=>self);
   try { for (let i=0;i<2;++i) {
    hooks.save(()=>i);
    for (let j=0;j<2;++j) { hooks.save(()=>j); hooks.work(); }
   }} catch(error) { hooks.error(error); }
   return hooks.finish(self);
  }
 }`],
];
const load = text => import('data:text/javascript;base64,'+Buffer.from(text).toString('base64'));
function observe(Fixture, fault) {
 const events=[], saved=[], thrown={}; const receiver=new Fixture();
 const hooks={
  save(read) {saved.push(read);},
  work() {events.push('work'); if(fault==='work') throw thrown;},
  error(error) {assert.equal(error,thrown); events.push('catch'); if(fault==='catch') throw thrown;},
  finish(self) {assert.equal(self,receiver); events.push('finish'); if(fault==='finish') throw thrown; return 42;},
  items:{[Symbol.iterator]() {
   events.push('iterator'); let step=0;
   return {next(){events.push('next'); if(fault==='next') throw thrown; return {done:step++>0,value:7};},
    return(){events.push('close'); if(fault==='close'||fault==='catch') throw thrown; return {done:true};}};
  }},
 };
 let result;
 try {result=receiver.run(hooks);} catch(error) {assert.equal(error,thrown); result='thrown';}
 return {events,result,saved:saved.map(read=>{const value=read();return value===receiver?'self':value;})};
}
let traces=0, refused=0;
try {
 for (const [name,program] of variants) for (const opt of [0,2]) {
  const js = join(root,name+'.js'), abc = join(root,`${name}-${opt}.abc`);
  writeFileSync(js,program);
  execFileSync(compiler,['--module','--merge-abc','--extension=js','--target-api-version=24',
    '--record-name=frame-fixture','--opt-level='+opt,'--output='+abc,js]);
  const out=join(root,`out-${name}-${opt}`);
  execFileSync(engine,[abc,out,'--workers','8','--debug-artifacts']);
  const {records}=JSON.parse(readFileSync(join(out,'manifest.json')));
  const record=records.find(x=>x.source_status!==2);
  assert.equal(record.source_approximate,undefined);
  if(name==='nested') {
   // The ordinary renewal proof itself is missing. A frame approximation
   // cannot waive that separate obligation merely because loops look similar.
   assert.equal(record.source_status,4);
   assert.ok(record.source_omitted_members[0].causes.some(x=>
     x.domain==='abcd::analysis::EnvironmentRenewalError' && x.value===9));
   ++refused; continue;
  }
  assert.equal(record.source_status,0);
  const recovered=(await load(readFileSync(join(out,record.source),'utf8'))).Fixture;
  const original=(await load(program)).Fixture;
  for(const fault of ['', 'work','next','close','catch','finish']) {
   assert.deepEqual(observe(recovered,fault),observe(original,fault),`${name}/O${opt}/${fault}`);
   ++traces;
  }
 }
 console.log(`${traces} exact neighboring traces and ${refused} independent renewal refusals passed`);
} finally {rmSync(root,{recursive:true,force:true});}
