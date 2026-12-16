// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, writeFileSync, copyFileSync, rmSync} from 'node:fs';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
import {createHash} from 'node:crypto';
const [structure,semantic,fixture,mode]=process.argv.slice(2);
const dir=mkdtempSync(join(tmpdir(),'abcd-rest-declarations-'));
const run=(exe,args,options={})=>{
  const r=spawnSync(exe,args,{encoding:'utf8',timeout:60000,...options});
  assert.equal(r.status,0,r.stderr+'\n'+r.stdout);return r.stdout;
};
const exported=(abc,out)=>{
 run(structure,[abc,out,'--workers','8','--value-source','--language-source']);
 const record=JSON.parse(readFileSync(join(out,'manifest.json'))).records.find(r=>r.source_status!==2);
 assert.ok(record);return record;
};
async function checkIndependentInvocationObjects(compiler) {
 const cases = [
  ['ordinary', 'export function gather(first, ...tail) { return [first, arguments, tail]; }', 1],
  ['no-fixed', 'export function gather(...tail) { return [undefined, arguments, tail]; }', 0],
  ['captured', 'export function gather(first, ...tail) { const saved = arguments; return () => [first, saved, tail]; }', 1],
  ['changed', `export function gather(first, ...tail) {
    first = 'changed'; tail[0] = 'tail changed'; return [first, arguments, tail];
  }`, 1],
  ['method', `export class Runner {
    gather(first, ...tail) { return [first, arguments, tail]; }
  }`, 1],
  ['async', `export async function gather(first, ...tail) {
    await first; return [first, arguments, tail];
  }`, 1],
 ];
 const object = {};
 const receiver = {};
 const argsList = [[], [undefined], [1, undefined], [0, false, object], [object, null, 0, 'extra']];
 const result = async (module, label, fixed, values) => {
  const method = label === 'method' ? new module.Runner() : receiver;
  const gather = label === 'method' ? method.gather : module.gather;
  assert.equal(gather.length, fixed);
  let pair = await gather.apply(method, values);
  if (label === 'captured') {
   const read = pair;
   pair = read();
   const repeated = read();
   assert.equal(pair[1], repeated[1]);
   assert.equal(pair[2], repeated[2]);
  }
  const [first, snapshot, tail] = pair;
  assert.ok(!Array.isArray(snapshot));
  assert.ok(Array.isArray(tail));
  assert.notEqual(snapshot, tail);
  assert.equal(snapshot.length, values.length);
  for (const [index, argument] of values.entries()) assert.equal(snapshot[index], argument);
  const tailValues = values.slice(fixed);
  if (label === 'changed') tailValues[0] = 'tail changed';
  assert.deepEqual(tail, tailValues);
  assert.equal(first, label === 'changed' ? 'changed' : fixed ? values[0] : undefined);
  snapshot[fixed] = receiver;
  assert.deepEqual(tail, tailValues);
  tail[0] = object;
  assert.equal(snapshot[fixed], receiver);
  return {first, initial: values.length, tail: tailValues};
 };
 let comparisons = 0;
 for (const [label, source, fixed] of cases) {
  const input = join(dir, `combined-${label}.js`);
  writeFileSync(input, source);
  const expected = await import('data:text/javascript,' + encodeURIComponent(source));
  for (const api of [18, 24]) for (const level of [0, 1, 2]) {
   const output = join(dir, `combined-${label}-${api}-O${level}`);
   const abc = output + '.abc';
   run(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
     `--opt-level=${level}`, `--output=${abc}`, input]);
   const record = exported(abc, output);
   assert.equal(record.source_status, 0, JSON.stringify({label, api, level, record}));
   const actual = await import(join(output, record.source));
   for (const args of argsList) {
    assert.deepEqual(await result(actual, label, fixed, args), await result(expected, label, fixed, args));
    ++comparisons;
   }
  }
 }
 return comparisons;
}
async function checkCompoundRestPredicates(compiler) {
 const cases = [
  ['rest-and', '...entries', 'entries && entries.length > 0 && !this.blocked', 'entries'],
  ['rest-conditional', '...entries', 'entries ? entries.length > 0 : entries', 'entries'],
  ['argument-and', 'entries', 'entries && entries.length > 0 && !this.blocked', 'entries'],
  ['rebound-argument', 'entries', 'entries && entries.length > 0 && !this.blocked',
   '(entries = this.replacement)'],
  ['rebound-rest', '...entries', 'entries && entries.length > 0 && !this.blocked',
   '(entries = this.replacement)'],
 ];
 const marker = {}, replacement = [];
 const observe = (gather, args, mode) => {
  const trace = [];
  const receiver = {
   get blocked() {
    trace.push('blocked');
    if (mode === 'condition-throws') throw marker;
    return mode === 'blocked';
   },
   get replacement() { trace.push('replace'); return replacement; },
   get consume() {
    trace.push('lookup');
    if (mode === 'lookup-throws') throw marker;
    return function (entries) {
     assert.equal(this, receiver);
     trace.push(['call', entries, entries === args[0], entries === replacement]);
     if (mode === 'call-throws') throw marker;
     return entries;
    };
   },
  };
  try {
   const value = gather.apply(receiver, args);
   return {trace, value, original: value === args[0], replaced: value === replacement};
  } catch (error) {
   assert.equal(error, marker);
   return {trace, thrown: true};
  }
 };
 let comparisons = 0;
 for (const [name, parameters, condition, consumed] of cases) {
  const source = `export function gather(${parameters}) {
    if (${condition}) return this.consume(${consumed});
    return 0;
  }`;
  const input = join(dir, `${name}.js`);
  writeFileSync(input, source);
  const original = await import('data:text/javascript,' + encodeURIComponent(source));
  const rest = parameters.startsWith('...');
  const packed = [marker, undefined, false];
  const inputs = rest ? [[], [marker], packed] : [[null], [[]], [packed]];
  for (const api of [18, 24]) for (const level of [0, 1, 2]) {
   const out = join(dir, `${name}-${api}-O${level}`);
   const abc = out + '.abc';
   run(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
     `--opt-level=${level}`, `--output=${abc}`, input]);
   const record = exported(abc, out);
   assert.equal(record.source_status, 0, JSON.stringify({name, api, level, record}));
   const recovered = await import(join(out, record.source));
   assert.equal(recovered.gather.length, original.gather.length);
   for (const args of inputs) {
    for (const mode of ['normal', 'blocked', 'condition-throws', 'lookup-throws', 'call-throws']) {
     assert.deepEqual(observe(recovered.gather, args, mode), observe(original.gather, args, mode));
     ++comparisons;
    }
   }
   if (rest && consumed === 'entries') assert.notEqual(observe(recovered.gather, packed, 'normal').value,
    observe(recovered.gather, packed, 'normal').value);
  }
 }
 return comparisons;
}
try {
 const manifest=JSON.parse(readFileSync(join(fixture,'manifest.json')));
 for(const [file,hash] of Object.entries(manifest.hashes))
  assert.equal(createHash('sha256').update(readFileSync(join(fixture,file))).digest('hex'),hash);
 if(mode==='--round-trip') {
 assert.equal(await checkIndependentInvocationObjects(manifest.compiler), 180);
 assert.equal(await checkCompoundRestPredicates(manifest.compiler), 450);
 assert.equal(createHash('sha256').update(readFileSync(manifest.compiler)).digest('hex'),manifest.compiler_sha256);
 }
 for (const [suffix, options] of [['', manifest.options], ['-O1', manifest.o1_options]]) {
   const out=join(dir,'engine'+suffix),abc=join(fixture,'rest'+suffix+'.abc'),record=exported(abc,out);
   assert.equal(record.source_status,0,JSON.stringify(record));
   const emitted=join(out,record.source);run(process.execPath,['--check',emitted]);
   const original=join(dir,'original.mjs');copyFileSync(join(fixture,'rest.js'),original);
   const runner=join(dir,'run.mjs');writeFileSync(runner,`
  import assert from 'node:assert/strict';const m=await import(process.argv[2]);let results=[];
  for(const name of ['find','captured','recursive']) {
   assert.equal(m[name].length,1);
   for(const mode of ['normal','value-throw','depth-throw','argument-throw'])
   for(const count of [0,1,3,7]) {
    const trace=[];const obj={get value(){trace.push('value');if(mode==='value-throw')throw new RangeError();return 'value';},get depth(){trace.push('depth');if(mode==='depth-throw')throw new SyntaxError();return 3;}};
    const input={};for(let i=0;i<count;++i)Object.defineProperty(input,i,{get(){trace.push('arg'+i);if(mode==='argument-throw'&&i===0)throw new URIError();return i===1?undefined:i;}});
    const invoke=()=>{const args=[];for(let i=0;i<count;++i)args.push(input[i]);return m[name](obj,...args);};
    let value,error;try{value=invoke();}catch(e){error=e.constructor.name;}
    results.push({name,mode,count,length:m[name].length,value,error,trace});
   }
   const a=m[name]({value:1,depth:1},null,false,0),b=m[name]({value:1,depth:1},null,false,0);
   assert.notEqual(a[1],b[1]);a[1].push('private');assert.deepEqual(b[1],[null,false,0]);
   assert.deepEqual(m[name]({value:1,depth:1})[1],[]);
   assert.deepEqual(m[name]({value:1,depth:1},undefined)[1],[undefined]);
  }
  console.log(JSON.stringify(results));`);
   const expected=run(process.execPath,[runner,original]);assert.equal(JSON.parse(expected).length,48);
   assert.equal(run(process.execPath,[runner,emitted]),expected);
   const source=readFileSync(emitted,'utf8'),mutation=source.replace('...arg1','arg1');
   assert.notEqual(mutation,source);const mutant=join(dir,'mutant.mjs');writeFileSync(mutant,mutation);
   const detected=spawnSync(process.execPath,[runner,mutant],{encoding:'utf8'});
   assert.ok(detected.status!==0||detected.stdout!==expected,'ordinary parameter substituted for rest must be observed');
   // The original scalar is staged in a private cell and overwritten before
   // any capturing helper can observe it. Check the emitted closure results.
   const captureOut=join(dir,'captured'+suffix),capture=exported(join(fixture,'captured_rest'+suffix+'.abc'),captureOut);
   assert.equal(capture.source_status,0,JSON.stringify(capture));
   const captured=await import(join(captureOut,capture.source));
   const marker={};
   for (const args of [[],[undefined],[null,false,marker]]) {
    for (const name of ['find','captured','recursive','independent']) assert.equal(captured[name].length,1);
    assert.deepEqual(captured.find(marker,...args),args);
    assert.deepEqual(captured.recursive(3,...args),args);
    assert.deepEqual(captured.captured(marker,...args),[marker,marker,args]);
    const [rest,object]=captured.independent(marker,...args);
    assert.strictEqual(object,marker);assert.deepEqual(rest,args);assert.notEqual(rest,captured.find(marker,...args));
   }
   // Compare the signature against the pinned compiler, using identical real
   // exports. String export aliases are adapted to identifier aliases only.
   if(mode==='--round-trip') {
   const recompiled=join(dir,'recompiled.abc'),input=join(dir,'rest.js');
   writeFileSync(input,source.replace(/as "([A-Za-z_$][\w$]*)"/g,'as $1'));
   run(manifest.compiler,[...options,'--output',recompiled,input]);
   const roundOut=join(dir,'round'+suffix),round=exported(recompiled,roundOut);
   const metadata=JSON.parse(readFileSync(join(out,record.metadata))),newMetadata=JSON.parse(readFileSync(join(roundOut,round.metadata)));
   for(const name of ['find','captured','recursive']) {
    const before=metadata.methods.find(m=>m.runtime_name===name),after=newMetadata.methods.find(m=>m.runtime_name===name);
    assert.ok(before&&after);assert.equal(before.abi.parameter_slots,2);assert.equal(after.abi.parameter_slots,2);
    const instructions=(file,method)=>run(semantic,[file,String(method.entity),'--instructions']).trim().split('\n').map(JSON.parse).filter(i=>i.opcode!==undefined);
    // Generated pinned dynamic ISA encoding values, imm8 and prefixed imm16.
    const kCopyRest=207,kWideCopyRest=3069;
    const rest=ops=>ops.filter(i=>i.opcode===kCopyRest||i.opcode===kWideCopyRest).map(i=>i.operands[0].bits);
    assert.deepEqual(rest(instructions(abc,before)),[1]);assert.deepEqual(rest(instructions(recompiled,after)),[1]);
   }
   }
 }
 console.log('96 engine/original rest scenarios; freshness, length 1, helpers, captures, getters/throws and signature mutation; captured-rest retains the private overwrite'+(mode==='--round-trip'?'; 3 signature round-trips keep COPYRESTARGS(1) / 2 formal slots; 180 arguments-and-rest comparisons; 450 compound predicate comparisons':''));
} finally {rmSync(dir,{recursive:true,force:true});}
