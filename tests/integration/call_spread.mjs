// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import {sdkTool} from '../support/test_inputs.mjs';
import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync,readFileSync,writeFileSync,copyFileSync,rmSync} from 'node:fs';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
import {createHash} from 'node:crypto';
const [structure,probe,fixture]=process.argv.slice(2);
const metadata=JSON.parse(readFileSync(join(fixture,'manifest.json')));
metadata.compiler=sdkTool('ABCD_PINNED_ES2ABC',process.platform==='darwin' && process.env.ABCD_SDK_COMPILER || metadata.compiler);
const dir=mkdtempSync(join(tmpdir(),'abcd-call-spread-'));
const run=(exe,args)=>{const r=spawnSync(exe,args,{encoding:'utf8',timeout:120000,maxBuffer:32*1024*1024});assert.equal(r.status,0,r.stderr);return r.stdout;};
try {
 for(const [file,hash] of Object.entries(metadata.hashes)) assert.equal(createHash('sha256').update(readFileSync(join(fixture,file))).digest('hex'),hash);
 assert.equal(createHash('sha256').update(readFileSync(metadata.compiler)).digest('hex'),metadata.compiler_sha256);
 assert.ok(metadata.options.includes('--opt-level=0'));
 for (const level of [0, 1]) {
   verifyCalls(mkdtempSync(join(dir, 'calls-O'+level+'-')),level);
 }
 function verifyCalls(dir,level) {
  const options=metadata.options.map(flag=>flag==='--opt-level=0' ? '--opt-level='+level : flag);
  const input=name=>{
    if (level===0) return join(fixture,name+'.abc');
    const abc=join(dir,name+'.abc');
    run(metadata.compiler,[...options,'--output='+abc,join(fixture,name+'.js')]);
    return abc;
  };
  const calls=input('calls');
  const rows=run(probe,[calls]).trim().split('\n').map(JSON.parse).filter(x=>x.type==='instruction');
  for(const opcode of metadata.opcodes) assert.ok(rows.some(x=>x.encoding.opcode===opcode));
  for(const row of rows.filter(x=>x.encoding.opcode===186)) {assert.equal(row.lift.status,'ok');assert.equal(row.lift.roles.form,1);}
  const out=join(dir,'out');run(structure,[calls,out,'--workers','8','--value-source','--language-source']);
  const manifest=JSON.parse(readFileSync(join(out,'manifest.json')));assert.equal(manifest.source_contract,'language_source_v10');
  const records=manifest.records.filter(r=>r.source_status!==2);assert.equal(records.length,1);
  const [record]=records;if(level===0)assert.equal(record.entity,metadata.record);assert.equal(record.source_status,0,JSON.stringify(record));
  const emitted=join(out,record.source);run(process.execPath,['--check',emitted]);
  const oracle=join(dir,'oracle.mjs');copyFileSync(join(fixture,'calls.js'),oracle);
  const runner=join(dir,'runner.mjs');
  writeFileSync(runner,`
  const m=await import(process.argv[2]); const mode=process.argv[3]; const log=[];
  const receiver={tag:42}; Object.defineProperty(receiver,'method',{configurable:true,get(){log.push('callee'); if(mode==='callee')throw new RangeError(); if(mode==='notCallable')return 7; return function(...args){log.push(['call',this===receiver,args]);return args;};}});
  const values={ [Symbol.iterator](){log.push('iterator');if(mode==='iterator')throw new TypeError();let i=0;return {next(){log.push('next');if(mode==='next')throw new SyntaxError();const n=i++;return {get done(){log.push('done');if(mode==='done')throw new ReferenceError();return n===2;},get value(){log.push('value');if(mode==='value')throw new EvalError();return n+10;}};}};}};
  const input={get first(){log.push('first');if(mode==='first')throw new RangeError();return 1;},get values(){log.push('values');return values;},get last(){log.push('last');if(mode==='rewrite')Object.defineProperty(receiver,'method',{value(){throw new Error('reread');},configurable:true});if(mode==='last')throw new URIError();return 2;}};
  let result,error;try {result=m.mixed(receiver,input);}catch(e){error=e.constructor.name;}
  const samples=[[],[1,,3],'a😀'];const ordinary=samples.map(v=>m.direct(function(...xs){return [this===undefined,xs];},v));
  const repeated=m.twice({method(...xs){return xs;}},[1],[2,3]);
  const caught=m.handled({method(){throw new RangeError();}},[]);
  const nestedLog=[];const array=[1,2,3];
  Object.defineProperty(array,'indexOf',{get(){nestedLog.push('indexOf.get');return function(x){nestedLog.push(['indexOf.call',this===array,x]);return Array.prototype.indexOf.call(this,x);};}});
  const xs={[Symbol.iterator](){nestedLog.push('iterator');return [1,2][Symbol.iterator]();}};
  const inner=function(...args){nestedLog.push(['inner',this===undefined,args]);if(mode==='childThrow')throw new TypeError();return 2;};
  let indexed,argument,nestedError;try{indexed=m.indexNested(array,inner,xs);argument=m.argumentNested(function(x,y){nestedLog.push(['outer',this===undefined,x,y]);return x+y;},inner,xs,4);}catch(e){nestedError=e.constructor.name;}
  console.log(JSON.stringify({result,error,log,ordinary,repeated,caught,indexed,argument,nestedError,nestedLog}));
  `);
  for(const mode of ['normal','callee','first','iterator','next','done','value','last','rewrite','notCallable','childThrow'])
    assert.equal(run(process.execPath,[runner,emitted,mode]),run(process.execPath,[runner,oracle,mode]),mode);
  // The second acquisition is an accepted difference, not an Ark oracle pass.
  const difference=run(process.execPath,['--input-type=module','-e',`
  const source={[Symbol.iterator](){let done=false;return {next(){if(done)return {done:true};done=true;return {done:false,value:7};}};}};
  const descriptor=Object.getOwnPropertyDescriptor(Array.prototype,Symbol.iterator);let direct,extra;
  Object.defineProperty(Array.prototype,Symbol.iterator,{configurable:true,get(){throw new RangeError();}});
  try {direct=((x)=>x)(...source);try{((x)=>x)(...[...source]);}catch(e){extra=e.constructor.name;}}
  finally{Object.defineProperty(Array.prototype,Symbol.iterator,descriptor);}
  console.log(JSON.stringify({direct,extra}));`]);
  assert.deepEqual(JSON.parse(difference),{direct:7,extra:'RangeError'});
  // Recompile the actual engine output, not the oracle source.
  // Pinned es2abc predates string-named export syntax. Adapt only identifier exports.
  const recompSource=join(dir,'calls.js');writeFileSync(recompSource,readFileSync(emitted,'utf8').replace(/ as "([A-Za-z_$][A-Za-z0-9_$]*)"/g,' as $1'));
  const recompAbc=join(dir,'roundtrip.abc');
  run(metadata.compiler,[...options,'--output='+recompAbc,recompSource]);
  const reRows=run(probe,[recompAbc]).trim().split('\n').map(JSON.parse).filter(x=>x.type==='instruction');
  const structures=rs=>{const methods=new Map();for(const r of rs){const id=r.method;const a=methods.get(id)||[];if(metadata.opcodes.includes(r.encoding.opcode))a.push(r.encoding.opcode);methods.set(id,a);}return [...methods.values()].filter(a=>a.includes(186)).map(a=>JSON.stringify(a)).sort();};
  assert.deepEqual(structures(reRows),structures(rows),'per-method createarray/spread/APPLY round-trip');
  for(const r of reRows.filter(x=>x.encoding.opcode===186))assert.equal(r.lift.roles.form,1);
  // Observe both original iterators and the detached calls across the nested
  // argument-array intervals. The historical fixture name keeps its hashes.
  const nestedOut = join(dir, 'nested');
  run(structure, [input('nested_refused'), nestedOut, '--workers', '8', '--value-source', '--language-source']);
  const nested = JSON.parse(readFileSync(join(nestedOut, 'manifest.json'))).records.find(row => row.source_status !== 2);
  assert.equal(nested.source_complete, true, JSON.stringify(nested));
  const nestedOracle = join(dir, 'nested-oracle.mjs');
  copyFileSync(join(fixture, 'nested_refused.js'), nestedOracle);
  const nestedRunner = join(dir, 'nested-runner.mjs');
  writeFileSync(nestedRunner, `
  const { spreadNested } = await import(process.argv[2]);
  const fault = process.argv[3];
  const events = [];
  const token = {};
  function note(site, value) { events.push(site); if (site === fault) throw token; return value; }
  function iterable(site, values) {
    return { get [Symbol.iterator]() { return note(site, () => values[Symbol.iterator]()); } };
  }
  function h(x) { events.push(['h', this === undefined, x]); return note('inner', iterable('output', [x, 2])); }
  function g(...args) { events.push(['g', this === undefined]); return note('outer', args); }
  let result;
  try { result = spreadNested(g, h, iterable('input', [1])); }
  catch (error) { if (error !== token) throw error; result = 'fault'; }
  console.log(JSON.stringify({ result, events }));
  `);
  for (const mode of ['normal', 'input', 'inner', 'output', 'outer']) {
    assert.equal(run(process.execPath, [nestedRunner, join(nestedOut, nested.source), mode]),
      run(process.execPath, [nestedRunner, nestedOracle, mode]), mode);
  }

 }
 // Async import keeps the original undefined load and its register transports.
 // The compiled detached and member calls share APPLY but carry different receivers.
 const asyncInput=join(dir,'async_calls.js');
 writeFileSync(asyncInput,`
 export async function direct(callee, ...args) { return callee(...args); }
 export async function indexed(object, key, ...args) {
   const callee = object[key];
   if (!callee) throw new RangeError('missing');
   return callee(...args);
 }
 export async function member(object, ...args) { return object.method(...args); }
 `);
 for(const opt of [0,1,2]) {
   const abc=join(dir,'async-O'+opt+'.abc'),dest=join(dir,'async-O'+opt);
   run(metadata.compiler,['--module','--merge-abc','--target-api-version=12','--opt-level='+opt,'--output='+abc,asyncInput]);
   run(structure,[abc,dest,'--workers','8','--value-source','--language-source']);
   const r=JSON.parse(readFileSync(join(dest,'manifest.json'))).records.find(r=>r.source_status!==2);
   assert.equal(r?.source_status,0,JSON.stringify(r));
   const {direct,indexed,member}=await import(join(dest,r.source));
   const seen=[],token=new SyntaxError('callee getter'),binding={};
   function detached(...args) { seen.push('detached'); assert.equal(this,undefined); return args; }
   const object={
     get saved() { seen.push('saved'); return detached; },
     get rejected() { throw token; },
     get method() {
       seen.push('method');
       return function(...args) { seen.push('member'); assert.equal(this,object); return args; };
     },
   };
   for(const args of [[],[binding,undefined]]) {
     const targetCalls=seen.length;
     for(const actual of [await direct(detached,...args),await indexed(object,'saved',...args),await member(object,...args)]) {
       assert.deepEqual(actual,args);
       if(args.length)assert.strictEqual(actual[0],binding);
     }
     assert.deepEqual(seen.slice(targetCalls),['detached','saved','detached','method','member']);
   }
   await assert.rejects(indexed(object,'rejected'),error=>error===token);
   await assert.rejects(indexed(object,'missing'),RangeError);
   await assert.rejects(direct(37,binding),TypeError);
 }
 // A source saved before the member lookup is still read at the spread.
 // Selection and array replay must keep the original getter and iterator order.
 const selectedCalls = [
   ['rest', 'receiver, input, key, ...tail', 'return receiver.post(input.read()?.field, input.b, ...tail);'],
   ['computed', 'receiver, input, key, ...tail', 'return receiver[key](input.publish(input.read()?.field), input.b, ...tail);'],
   ['saved', 'receiver, input', 'const items = input.items; return receiver.post(input.read()?.field, input.b, ...items);'],
   ['spreadFirst', 'receiver, input, key, ...tail', 'return receiver.post(...tail, input.read()?.field, input.b);'],
   ['inline', 'receiver, input', 'return receiver.post(input.read()?.field, input.b, ...input.items);'],
 ];
 const loadRun = async text => (await import(`data:text/javascript,${encodeURIComponent(text)}`)).run;
 function observeSelected(call, absent, fault, replace) {
   const events = [], token = {}, item = {};
   const event = (label, value) => {
     events.push(label);
     if (label === fault) throw token;
     return value;
   };
   const receiver = {
     get post() {
       return event('get post', function (...values) {
         assert.equal(this, receiver);
         event('post');
         return values.map(value => value === item ? 'original item' : value);
       });
     },
   };
   const input = {
     read() {
       if (replace) Object.defineProperty(receiver, 'post', {value: () => event('replacement')});
       return event('read', absent ? null : {get field() { return event('field', item); }});
     },
     get publish() {
       return event('get publish', function (value) {
         assert.equal(this, input);
         return event('publish', value);
       });
     },
     get b() { return event('b', 7); },
     get items() {
       return event('get items', {
         get [Symbol.iterator]() {
           return event('get iterator', () => {
             event('iterator');
             let first = true;
             return {next() {
               const done = !first;
               first = false;
               return event('next', {
                 get done() { return event('done', done); },
                 get value() { return event('value', item); },
               });
             }};
           });
         },
       });
     },
   };
   try {
     return {result: call(receiver, input, 'post', item, 13), events};
   } catch (error) {
     assert.equal(error, token);
     return {threw: true, events};
   }
 }
 for (const [name, parameters, body] of selectedCalls) {
   const source = `export function run(${parameters}) { ${body} }`;
   const original = await loadRun(source);
   const js = join(dir, `${name}.js`);
   writeFileSync(js, source);
   for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
     const dest = join(dir, `${name}-${api}-O${opt}`), abc = dest + '.abc';
     const options = ['--module', '--merge-abc', `--target-api-version=${api}`, `--opt-level=${opt}`];
     run(metadata.compiler, [...options, `--output=${abc}`, js]);
     run(structure, [abc, dest, '--workers', '8', '--value-source', '--language-source']);
     const selected = JSON.parse(readFileSync(join(dest, 'manifest.json'))).records.find(row => row.source_status !== 2);
     assert.equal(selected?.source_complete, true, `${name}/${api}/O${opt}: ${JSON.stringify(selected?.source_failure)}`);
     const recovered = await loadRun(readFileSync(join(dest, selected.source), 'utf8'));
     for (const absent of [false, true]) for (const replace of [false, true]) {
       const {events} = observeSelected(original, absent, undefined, replace);
       for (const fault of [undefined, ...new Set(events)]) {
         assert.deepEqual(observeSelected(recovered, absent, fault, replace),
           observeSelected(original, absent, fault, replace), `${name}/${api}/O${opt}/${absent}/${replace}/${fault}`);
       }
     }
   }
 }

} finally {rmSync(dir,{recursive:true,force:true});}
