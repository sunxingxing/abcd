// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import {recordNodeEvidence} from '../support/isa/oracle_evidence.mjs';
import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync,readFileSync,writeFileSync,copyFileSync,rmSync} from 'node:fs';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
const [structure,fixtures]=process.argv.slice(2),dir=mkdtempSync(join(tmpdir(),'abcd-guarded-stores-'));
const run=(exe,args)=>{const p=spawnSync(exe,args,{encoding:'utf8',timeout:120000});assert.ifError(p.error);return p;};
try{
 const output=join(dir,'out'),exported=run(structure,[join(fixtures,'stores.abc'),output,'--value-source','--language-source']);assert.equal(exported.status,0,exported.stderr);
 const row=JSON.parse(readFileSync(join(output,'manifest.json'))).records.find(r=>r.source_status!==2);assert.equal(row.source_status,0,JSON.stringify(row));
 const emitted=join(output,row.source),text=readFileSync(emitted,'utf8');assert.equal(run(process.execPath,['--check',emitted]).status,0);
 const original=join(dir,'original.mjs');copyFileSync(join(fixtures,'stores.js'),original);
 const runner=join(dir,'runner.mjs');writeFileSync(runner,`
 globalThis.trace=[];const mode=process.argv[3];
 globalThis.prepare=next=>{trace.push(['rhs',next?.tag]);if(mode==='rhs')throw new RangeError();return mode==='undefined'?undefined:next;};
 if(mode==='lookup')Object.defineProperty(globalThis,'prepare',{get(){trace.push(['lookup']);throw new SyntaxError();},configurable:true});
 const m=await import(process.argv[2]);
 const same=m.makeWriter();const a={tag:'first'},b={tag:'second'};const first=same(a);const observed=m.observe();const second=m.writer(b);
 console.log(JSON.stringify({early:m.early,earlyRead:m.earlyRead,late:m.late,first,observed,second,after:m.observe(),firstIdentity:first===a,secondIdentity:second===b,name:same.name,length:same.length,trace}));
 `);
 let count=0;for(const mode of ['none','rhs','undefined','lookup']){
  const a=run(process.execPath,[runner,original,mode]),b=run(process.execPath,[runner,emitted,mode]);assert.equal(a.status,0,a.stderr);assert.equal(b.status,0,b.stderr);assert.equal(b.stdout,a.stdout,mode);++count;
 }
 const capture=/let (local\d+) = \{tag: "initial"\}/.exec(text)?.[1];assert.ok(capture,text);
 const guard=`${capture};\n`;assert.ok(text.includes(guard));
 const mutations=[
  text.replace(guard,''),
  `let ${capture};\n`+text.replace(`let ${capture} = {tag: "initial"}`,`${capture} = {tag: "initial"}`),
  text.replace(`${capture} = value1`, `${capture} = {tag: "wrong"}`),
  text.replace('globalThis.prepare(arg0)', '(globalThis.trace.push("reordered"), globalThis.prepare(arg0))'),
 ];
 // Removing only the explicit guard retains PutValue's native TDZ check; that
 // mutation is intentionally equivalent and must NOT be called detected.
 const equivalent=join(dir,'equivalent.mjs');writeFileSync(equivalent,mutations[0]);
 assert.equal(run(process.execPath,[runner,equivalent,'none']).stdout,run(process.execPath,[runner,original,'none']).stdout);
 for(const [i,mutant] of mutations.slice(1).entries()){
  assert.notEqual(mutant,text);const file=join(dir,`mutant${i}.mjs`);writeFileSync(file,mutant);
  const a=run(process.execPath,[runner,original,'none']),b=run(process.execPath,[runner,file,'none']);assert.ok(b.status!==0||a.stdout!==b.stdout,'undetected mutation '+i);
 }
 recordNodeEvidence({abc:join(fixtures,'stores.abc'),output,original,producer:import.meta.url,cases:count,engine:structure});
 console.log(`guarded_stores: ${count} Node scenarios; 3 observed mutations; native-TDZ equivalent control`);

 const argumentRunner = join(dir, 'argument-store-run.mjs');
 writeFileSync(argumentRunner, `
 import assert from 'node:assert/strict';
 const {setup, named, computed} = await import(process.argv[2]);
 const shared = process.argv[3] === 'shared-argument';
 const results = [];
 for (const mode of shared ? ['normal', 'getter', 'call'] : ['normal', 'getter', 'rhs', 'call', 'rewrite']) {
   const trace = [];
   const receiver = {};
   const marker = shared ? receiver : {};
   const get = () => {
     trace.push('lookup');
     if (mode === 'getter') throw new RangeError();
     return function(tag, value) {
       trace.push([tag, this === receiver, value === marker]);
       if (mode === 'call') throw new SyntaxError();
       return value;
     };
   };
   const installGetter = () => Object.defineProperty(receiver, 'accept', {get, configurable:true});
   installGetter();
   globalThis.prepare = input => {
     trace.push(['rhs', input === receiver]);
     if (mode === 'rhs') throw new URIError();
     if (mode === 'rewrite') {
       Object.defineProperty(receiver, 'accept', {
         value: () => { trace.push('replacement'); return null; },
         configurable:true,
       });
     }
     return marker;
   };
   let early, read;
   const apply = setup(receiver, (callback, observe) => {
     read = observe;
     early = callback(receiver);
   });
   const expected = mode === 'getter' ? 'RangeError' : mode === 'rhs' ? 'URIError' : 'ReferenceError';
   assert.equal(early?.constructor?.name, expected);
   assert.deepEqual(trace, shared || mode === 'getter' ? ['lookup'] : ['lookup', ['rhs', true]]);
   trace.length = 0;
   installGetter();
   const late = apply(receiver);
   const stored = read();
   results.push([mode, late === marker ? 'marker' : late?.constructor?.name, stored === marker, trace]);
 }
 if (shared) for (const invoke of [
   (r, t, v) => named(r, t, v),
   (r, t, v) => computed(r, t, {toString() { t.key(); return 'after'; }}, v),
 ]) for (const mode of ['normal', 'getter', 'setter', 'call', 'replace']) {
   const trace = [];
   const value = {};
   let stored;
   const target = {
     key() { trace.push('key'); },
     set before(input) { trace.push(['before', input === value]); },
     set after(input) {
       trace.push(['after', input === value]);
       if (mode === 'setter') throw new TypeError();
       stored = input;
       if (mode === 'replace')
         Object.defineProperty(receiver, 'accept', {value: () => { trace.push('replacement'); }});
     },
   };
   const receiver = {get accept() {
     trace.push('lookup');
     if (mode === 'getter') throw new RangeError();
     return function(tag, first, second) {
       trace.push([tag, this === receiver, first === value, second === value]);
       if (mode === 'call') throw new SyntaxError();
       return first;
     };
   }};
   let result;
   try { result = invoke(receiver, target, value); } catch (error) { result = error; }
   results.push([mode, result === value ? 'value' : result?.constructor?.name, stored === value, trace]);
 }
 console.log(JSON.stringify(results));
 `);
 const argumentResult = (file, name) => {
   const result = run(process.execPath, [argumentRunner, file, name]);
   assert.equal(result.status, 0, result.stderr);
   return result.stdout;
 };
 for (const name of ['argument-store', 'shared-argument']) {
   const oracle = join(dir, name + '-oracle.mjs');
   copyFileSync(join(fixtures, name + '.js'), oracle);
   const expectedArgument = argumentResult(oracle, name);
   for (const level of ['O0', 'O1', 'O2']) {
     const out = join(dir, `${name}-${level}`);
     const abc = join(fixtures, `${name}-${level}.abc`);
     const recovery = run(structure, [abc, out, '--value-source', '--workers', '8']);
     assert.equal(recovery.status, 0, recovery.stderr);
     const record = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.find(r => r.source_status !== 2);
     assert.ok(record?.source_complete, JSON.stringify(record));
     assert.equal(argumentResult(join(out, record.source), name), expectedArgument, `${name}/${level}`);
   }
 }
}finally{rmSync(dir,{recursive:true,force:true});}
