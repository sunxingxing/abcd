// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {copyFileSync,mkdtempSync,readFileSync,writeFileSync,rmSync} from 'node:fs';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
const [structure,probe,fixture,compiler,semantic]=process.argv.slice(2);
const dir=mkdtempSync(join(tmpdir(),'abcd-concurrent-async-'));
const run=(exe,args,status=0)=>{const p=spawnSync(exe,args,{encoding:'utf8',timeout:180000,maxBuffer:64*1024*1024});assert.ifError(p.error);assert.equal(p.status,status,p.stdout+'\n'+p.stderr);return p.stdout;};
const inspect=file=>JSON.parse(run(probe,[file]));
try {
 // Captures belong only to the parameter prelude. Repeated reads of one
 // cell and independent cells must both survive signature reconstruction.
 const load = async source => (await import('data:text/javascript,' + encodeURIComponent(source))).choose;
 for (const [variant, defaults] of Object.entries({
   single: 'a = low', distinct: 'a = low, b = high', shared: 'a = low, b = low',
 })) for (const level of [0, 1, 2]) {
   const base = join(dir, variant + level);
   const program = `const low = 5, high = 8;
     export async function choose(x, ${defaults}) {
       "use concurrent";
       return (await x) + a ${variant === 'single' ? '' : '+ b'};
     }`;
   const compile = (name, text) => {
     writeFileSync(name + '.js', text);
     run(compiler, ['--module', '--merge-abc', '--target-api-version=18', '--record-name=choose',
       '--opt-level=' + level, '--output=' + name + '.abc', name + '.js']);
   };
   compile(base, program);
   run(structure, [base + '.abc', base, '--workers', '8', '--debug-artifacts']);
   const row = JSON.parse(readFileSync(join(base, 'manifest.json'))).records.find(r => r.source_status !== 2);
   assert.equal(row.source_status, 0, JSON.stringify(row));
   const text = readFileSync(join(base, row.source), 'utf8');
   assert.match(text, /"use concurrent";/);
   const original = await load(program), recovered = await load(text);
   assert.equal(recovered.length, original.length);
   for (const args of [[1], [1, undefined, 0], [2, null, 3], [3, 9]])
     assert.equal(await recovered(...args), await original(...args));
   compile(base + '-roundtrip', text);
   const metadata = name => {
     const {kind, annotation_present, requests} = inspect(name + '.abc').find(r => r.functions.length).functions[0];
     return {kind, annotation_present, requests};
   };
   assert.deepEqual(metadata(base + '-roundtrip'), metadata(base));
   const invalid = base + '-body.js';
   writeFileSync(invalid, program.replace('(await x)', '(await x) + low'));
   const rejected = spawnSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
     '--output=' + invalid + '.abc', invalid], {encoding: 'utf8'});
   assert.match(rejected.stderr + rejected.stdout, /Concurrent function should only use import variable or local variable/);
 }
 // Parameter-only imports must not become concurrent body dependencies.
 for (const [variant, params] of Object.entries({
   direct: 'x, y = provider', named: 'x, y = provider.key',
   marker: 'x, a = undefined, y = provider.key', earlier: 'x, a = 1, y = provider.key',
   body: 'x, a = 1, y',
 })) for (const level of [0, 1, 2]) {
   const base = join(dir, variant + level);
   const body = variant === 'body' ? 'if (y === undefined) y = provider.key;' : '';
   const program = `import {provider} from "./defaults";
     import {use} from "./main";
     export async function choose(${params}) {
       "use concurrent";
       ${body}
       return use(y);
     }`;
   const compile = (name, text) => {
     writeFileSync(name + '.js', text);
     run(compiler, ['--module', '--merge-abc', '--target-api-version=18', '--record-name=choose',
       '--opt-level=' + level, '--output=' + name + '.abc', name + '.js']);
     return inspect(name + '.abc').find(r => r.functions.length).functions[0].requests;
   };
   const requests = compile(base, program);
   run(structure, [base + '.abc', base, '--workers', '8', '--debug-artifacts']);
   const row = JSON.parse(readFileSync(join(base, 'manifest.json'))).records.find(r => r.source_status !== 2);
   assert.equal(row.source_status, 0, JSON.stringify(row));
   const text = readFileSync(join(base, row.source), 'utf8');
   const {method} = inspect(base + '.abc').find(r => r.functions.length).functions[0];
   const record = JSON.parse(run(semantic, [base + '.abc', String(method), '--record-source']));
   assert.equal(record.source_complete, true);
   assert.equal(record.source, text);
   assert.deepEqual(compile(base + '-again', text), requests);
   const evaluate = async source => {
     const trace = [], marker = {};
     const provider = {get key() { trace.push('get'); if (fail) throw marker; return 7; }};
     const use = v => v === provider ? 'object' : v;
     const choose = new Function('provider', 'use', source.replace(/^\s*import .*;$/gm, '')
       .replace('export async', 'async').replace(/export \{.*\};/, '') + '\nreturn choose;')(provider, use);
     const values = [choose.length];
     let fail = false;
     for (const v of [undefined, null, 0, undefined]) {
       try { values.push(await choose(...(params.includes('a =') ? [0, undefined, v] : [0, v]))); }
       catch (e) { assert.equal(e, marker); values.push('caught'); }
       fail = true;
     }
     return {trace, values};
   };
   assert.deepEqual(await evaluate(text), await evaluate(program));
 }
 // O0 retains these register copies in the notification proof. The source
 // tree eliminates them, but still owns the original async evidence.
 let expectedCopies;
 for (const count of [32, 256]) {
  const input = join(dir, `copies-${count}.js`);
  writeFileSync(input, 'export async function copied(value) {\n  "use concurrent";\n' +
      '  let result = await value;\n' + '  result = result;\n'.repeat(count) + '  return result;\n}\n');
  for (const level of [0, 1, 2]) {
   const abc = join(dir, `copies-${count}-o${level}.abc`);
   run(compiler, ['--module', '--merge-abc', `--opt-level=${level}`, '--record-name=copies',
       `--output=${abc}`, input]);
   const output = join(dir, `copies-${count}-o${level}`);
   run(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
   const record = JSON.parse(readFileSync(join(output, 'manifest.json'))).records.find(r => r.source_status !== 2);
   assert.equal(record?.source_status, 0, JSON.stringify(record));
   const source = readFileSync(join(output, record.source), 'utf8');
   assert.match(source, /"use concurrent";/);
   expectedCopies ??= source;
   assert.equal(source, expectedCopies);
  }
 }
 const out=join(dir,'out');run(structure,[join(fixture,'functions.abc'),out,'--value-source','--language-source','--workers','8']);
 const record=JSON.parse(readFileSync(join(out,'manifest.json'))).records.find(r=>r.source_status!==2);
 assert.equal(record.source_status,0,JSON.stringify(record));
 const source=readFileSync(join(out,record.source),'utf8');
 assert.equal((source.match(/"use concurrent";/g)||[]).length,6);assert.equal((source.match(/async function/g)||[]).length,6);
 const before=inspect(join(fixture,'functions.abc')).find(r=>r.functions.length);assert.equal(before.functions.length,6);
 const emitted=join(dir,'emitted.js');writeFileSync(emitted,source);
 const summarize=f=>({name:f.name,kind:f.kind,sendable:f.sendable,annotation_present:f.annotation_present,requests:f.requests,async_protocol:f.async_protocol});
 for (const level of [0, 1]) {
   const abc=join(dir,'emitted.abc');run(compiler,['--module','--merge-abc','--opt-level='+level,`--record-name=${before.record.slice(1,-1)}`,'--source-file=functions.js',`--output=${abc}`,emitted]);
   const after=inspect(abc).find(r=>r.record===before.record);assert.ok(after);
   for(const key of ['requests','request_phases','imports','namespace_imports','exports','indirect_exports','star_exports'])assert.deepEqual(after[key],before[key],key);
   assert.deepEqual(after.functions.map(summarize).sort((a,b)=>a.name.localeCompare(b.name)),before.functions.map(summarize).sort((a,b)=>a.name.localeCompare(b.name)));
   for(const f of [...before.functions,...after.functions]) {
    assert.equal(f.kind,7);assert.equal(f.sendable,false);assert.equal(f.async_protocol,true);
    assert.equal(f.completion_verified,true);assert.equal(f.async_owner_verified,true);
    // Both unconditional throws lose their unreachable implicit return at O1.
    const onlyRejects = level === 1 && after.functions.includes(f) && ['before', 'after'].includes(f.name);
    assert.equal(f.resolve_ports, onlyRejects ? 0 : 1);assert.equal(f.reject_ports,1);assert.equal(f.notifications,f.resolve_ports+f.reject_ports);
   }
   const erased=join(dir,'erased.js'),erasedAbc=join(dir,'erased.abc');writeFileSync(erased,source.replaceAll('"use concurrent";',''));
   run(compiler,['--module','--merge-abc','--opt-level='+level,'--record-name=erased',`--output=${erasedAbc}`,erased]);assert.equal(inspect(erasedAbc).find(r=>r.record==='Lerased;').functions.length,0);
 }
 writeFileSync(join(dir,'package.json'),'{"type":"module"}');copyFileSync(join(fixture,'dependency.js'),join(dir,'dependency.js'));
 const original=join(dir,'original.mjs'),recovered=join(dir,'recovered.mjs');copyFileSync(join(fixture,'functions.js'),original);writeFileSync(recovered,source);
 const harness=join(dir,'harness.mjs');writeFileSync(harness,`
 const m=await import(process.argv[2]);const trace=[],values=[];
 async function test(name,input) {if(input instanceof Promise)input.catch(()=>{});trace.push('call:'+name);const p=m[name](input,trace);trace.push('returned:'+String(p instanceof Promise));queueMicrotask(()=>trace.push('micro:'+name));try{values.push(await p)}catch(e){values.push(e.constructor.name)}trace.push('complete:'+name)}
 await test('success',3);await test('after',4);await test('rejected',Promise.reject(new SyntaxError('rejected')));await test('returned',Promise.resolve(9));await test('returned',{then(resolve){trace.push('thenable');resolve('thenable-value')}});await test('returned',Promise.reject(new EvalError('promise')));await test('handled',4);await test('handled',Promise.reject(new URIError('caught')));
 trace.push('call:before');const p=m.before(trace);trace.push('returned:'+String(p instanceof Promise));queueMicrotask(()=>trace.push('micro:before'));try{await p}catch(e){values.push(e.constructor.name)}
 console.log(JSON.stringify({values,trace}));`);
 const expected=run(process.execPath,[harness,original]);assert.equal(run(process.execPath,[harness,recovered]),expected);
 const mutation=join(dir,'mutation.mjs');writeFileSync(mutation,source.replace('return arg0;', 'return 31;'));
 assert.notEqual(run(process.execPath,[harness,mutation]),expected,'wrong Promise resolution mutation');
 run(process.execPath,['--check',recovered]);
 // Round 78 independently proves this wrapper's formerly-unproved catch
 // inputs. Keep the completion, notification and directive checks end to end.
 const cleanup=join(dir,'cleanup');run(structure,[join(fixture,'finally.abc'),cleanup,'--value-source','--language-source','--workers','8']);
 const c=JSON.parse(readFileSync(join(cleanup,'manifest.json'))).records.find(r=>r.source_status!==2);assert.equal(c.source_status,0);
 const cleanupSource=readFileSync(join(cleanup,c.source),'utf8');assert.equal((cleanupSource.match(/"use concurrent";/g)||[]).length,1);
 const cleanupBefore=inspect(join(fixture,'finally.abc')).find(r=>r.functions.length);
 assert.ok(cleanupBefore.functions.every(f=>f.completion_verified&&f.async_owner_verified));
 const cleanupJs=join(dir,'cleanup.js'),cleanupAbc=join(dir,'cleanup.abc');writeFileSync(cleanupJs,cleanupSource);
 for (const level of [0, 1]) {
   run(compiler,['--module','--merge-abc','--opt-level='+level,`--record-name=${cleanupBefore.record.slice(1,-1)}`,'--source-file=finally.js',`--output=${cleanupAbc}`,cleanupJs]);
   const cleanupAfter=inspect(cleanupAbc).find(r=>r.record===cleanupBefore.record);assert.ok(cleanupAfter);
   assert.deepEqual(cleanupAfter.functions.map(summarize),cleanupBefore.functions.map(summarize));
   assert.ok(cleanupAfter.functions.every(f=>f.completion_verified&&f.async_owner_verified));
 }
 const cleanupOriginal=join(dir,'cleanup-original.mjs'),cleanupRecovered=join(dir,'cleanup-recovered.mjs');
 copyFileSync(join(fixture,'finally.js'),cleanupOriginal);writeFileSync(cleanupRecovered,cleanupSource);
 const cleanupHarness=join(dir,'cleanup-harness.mjs');writeFileSync(cleanupHarness,`
 const m=await import(process.argv[2]);const trace=[],values=[];
 for(const reject of [false,true]){trace.push('call');const input=reject?Promise.reject(new TypeError('input')):Promise.resolve(7);const p=m.cleanup(input,trace);trace.push('returned');queueMicrotask(()=>trace.push('micro'));try{values.push(await p)}catch(e){values.push(e.constructor.name)}trace.push('settled')}
 console.log(JSON.stringify({values,trace}));`);
 assert.equal(run(process.execPath,[cleanupHarness,cleanupRecovered]),run(process.execPath,[cleanupHarness,cleanupOriginal]));
 run(process.execPath,['--check',cleanupRecovered]);
 console.log('6 async concurrent functions: exact kind/annotation/module table round trip; raw Promise/resolve/reject notify ports; Node resolution, rejection and microtask traces; mutations. Finally-await now independently verified, recompiled and Node-compared (benign finally only). Taskpool unverified.');
} finally {rmSync(dir,{recursive:true,force:true});}
