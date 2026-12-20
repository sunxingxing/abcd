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

async function observeNested(Fixture, outer, inner, mode) {
 const receiver = new Fixture(), events = [], saved = [];
 const hooks = {
  outer, inner,
  save(read) { saved.push(read); },
  async work(first, second) { events.push(['work', first, second]); },
  error(error) { throw error; },
  done(self) { assert.equal(self, receiver); events.push('done'); return 'done'; },
  finish(self) { assert.equal(self, receiver); events.push('finish'); return 'finish'; },
 };
 const result = await receiver.run(hooks, mode);
 return {result, events, captures: saved.map(read => {
  const value = read();
  return value === receiver ? 'self' : value;
 })};
}

let traces=0, approximateTraces=0;
try {
 for (const [name,program] of variants) for (const opt of [0,1,2]) {
  const js = join(root,name+'.js'), abc = join(root,`${name}-${opt}.abc`);
  writeFileSync(js,program);
  execFileSync(compiler,['--module','--merge-abc','--extension=js','--target-api-version=24',
    '--record-name=frame-fixture','--opt-level='+opt,'--output='+abc,js]);
  const out=join(root,`out-${name}-${opt}`);
  execFileSync(engine,[abc,out,'--workers','8','--debug-artifacts']);
  const {records}=JSON.parse(readFileSync(join(out,'manifest.json')));
  const record=records.find(x=>x.source_status!==2);
  if(name==='nested') {
   // Ordinary execution is available even if alternative exception routes
   // still lack a native frame-selection proof.
   assert.equal(record.source_status,5);
   assert.equal(record.source_approximate,true);
   assert.equal(record.source_complete,false);
   assert.equal(record.source_conditional_bindings[0].approximation,'ordinary-lexical-bindings');
   const recovered=(await load(readFileSync(join(out,record.approximate_source),'utf8'))).Fixture;
   const original=(await load(program)).Fixture;
   for (const [outer, inner] of [[[], [2]], [[1], []], [[1], [2]]]) {
    for (const mode of ['init', 'return']) {
     assert.deepEqual(await observeNested(recovered,outer,inner,mode),
      await observeNested(original,outer,inner,mode),`nested/O${opt}/${outer}/${inner}/${mode}`);
     ++approximateTraces;
    }
   }
   continue;
  }
  assert.equal(record.source_approximate,undefined);
  assert.equal(record.source_status,0);
  const recovered=(await load(readFileSync(join(out,record.source),'utf8'))).Fixture;
  const original=(await load(program)).Fixture;
  for(const fault of ['', 'work','next','close','catch','finish']) {
   assert.deepEqual(observe(recovered,fault),observe(original,fault),`${name}/O${opt}/${fault}`);
   ++traces;
  }
 }
 // Data-only buffers cannot capture a frame selected on an exceptional
 // arrival. A method template can, even when the other fields match.
 for (const [name, expression] of [
  ['data', '{tag:1, value:self}'],
  ['nestedData', '{tag:1, pair:{active:true,value:self}}'],
  ['method', '{tag:1, read(){return self}}'],
 ]) for (const numeric of [false, true]) {
  const outer = numeric ? 'let x=0; x<2; ++x' : 'const x of a';
  const inner = numeric ? 'a' : 'x';
  const exit = numeric ? 'break;' : 'if(h(y)) return y;';
  const program = `export class Fixture {
   run(a,h) {
    let self=this; h(()=>self);
    try {
     for (${outer}) {
      h(()=>x);
      for (const y of ${inner}) { h(()=>y); ${exit} }
      ${numeric ? '' : 'break;'}
     }
    } catch(e) { h(e); }
    return h(${expression});
   }
  }`;
  const label = name + numeric;
  const js = join(root,label+'.js'), abc = join(root,label+'.abc'), out = join(root,label);
  writeFileSync(js,program);
  execFileSync(compiler,['--module','--merge-abc','--extension=js','--target-api-version=24',
    '--record-name=frame-fixture','--output='+abc,js]);
  execFileSync(engine,[abc,out,'--workers','8','--debug-artifacts']);
  const record = JSON.parse(readFileSync(join(out,'manifest.json'))).records.find(r=>r.source_status!==2);
  if (name==='method') {
   assert.equal(record.source_status,4,label);
   assert.ok(record.source_omitted_members.length,label);
   continue;
  }
  assert.equal(record.source_status,numeric ? 0 : 5,label);
  assert.equal(record.source_omitted_members,undefined);
  const text = readFileSync(join(out,record.source ?? record.approximate_source),'utf8');
  const {Fixture} = await load(text);
  // A close fault selects the Ark shared function environment. A next
  // fault keeps the ordinary receiver slot (see break_close_frame.mjs).
  if (numeric) for (const phase of ['next', 'close']) {
   const instance = new Fixture();
   const fault = new Error('close');
   const events = [];
   const iterable = {[Symbol.iterator]() {
    return {next() { if (phase === 'next') throw fault; return {value: 1, done: false}; },
            return() { events.push('close'); throw fault; }};
   }};
   const result = instance.run(iterable, value => {
    if (value === fault) events.push('caught');
    return value;
   });
   assert.deepEqual(events, phase === 'next' ? ['caught'] : ['close', 'caught'], label);
   const shared = function () { 'use sendable'; }.constructor;
   assert.equal((result.pair ?? result).value, phase === 'next' ? instance : shared, label);
  }
  for (const nonempty of [true,false]) {
   const instance = new Fixture();
   const input = nonempty ? (numeric ? [1] : [[1]]) : [];
   const result = instance.run(input, value => typeof value === 'object' ? value : false);
   assert.equal(result.tag,1);
   assert.equal((result.pair ?? result).value,instance);
  }
 }
 console.log(`${traces} exact traces and ${approximateTraces} ordinary-path traces from approximate output passed`);
} finally {rmSync(root,{recursive:true,force:true});}
