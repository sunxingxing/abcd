// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, rmSync, writeFileSync} from 'node:fs';
import {readFile} from 'node:fs/promises';
import {join} from 'node:path';
const load=async p=>import('data:text/javascript;base64,'+Buffer.from(await readFile(p,'utf8')).toString('base64'));

async function checkPrivateRestStores(engine, compiler, build) {
 const directory = mkdtempSync(join(build, 'abcd-object-rest-cells-'));
 const programs = [
  ['normal', `export function run(source = {}) {
   const {first = false, second = false, ...rest} = source;
   return [first, () => second, rest];
  }`, true],
  ['phased', `export async function run(source = {}) {
   const {first = false, second = false, ...rest} = source;
   await 0;
   return [first, () => second, rest];
  }`, true],
  ['observed', `export function run(source, register) {
   const get = () => second;
   register(get);
   var {first = false, second = false, ...rest} = source;
   return [first, get, rest];
  }`, false],
  ['caught', `export function run(source, register) {
   var second;
   const get = () => second;
   register(get);
   try {
    var {first = false, second = false, ...rest} = source;
    return [first, get, rest];
   } catch (error) { return get(); }
  }`, false],
 ];
 const marker = Symbol('get failed');
 const symbol = Symbol('enumerable tail');
 const observe = async (run, value, failure) => {
  const events = [];
  let capture;
  const register = get => { capture = get; };
  const input = {};
  for (const [key, result] of [['first', undefined], ['second', value], ['tail', 8], [symbol, 9]]) {
   Object.defineProperty(input, key, {enumerable: true, get() {
    assert.equal(this, input);
    events.push(key);
    if (key === 'tail' && capture) events.push(['captured', capture()]);
    if (key === failure) throw marker;
    return result;
   }});
  }
  try {
   const output = await run(input, register);
   if (!Array.isArray(output)) return {events, caught: output};
   const [first, get, rest] = output;
   return {events, first, second: get(), rest};
  } catch (error) {
   assert.equal(error, marker);
   return {events, threw: true};
  }
 };
 let cases = 0;
 try {
  for (const [name, source, complete] of programs) {
   const input = join(directory, `${name}.js`);
   writeFileSync(input, source);
   const original = await load(input);
   if (!complete) {
    const result = await observe(original.run, undefined, name === 'caught' ? 'tail' : undefined);
    assert.deepEqual(result.events[3], ['captured', false], name);
    if (name === 'caught') assert.equal(result.caught, false);
   }
   for (const level of [0, 1, 2]) {
    const output = join(directory, `${name}-O${level}`);
    const abc = output + '.abc';
    execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24',
     `--opt-level=${level}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(await readFile(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    if (!complete) {
     assert.equal(record.source_status, 3, `${name}/O${level}`);
     continue;
    }
    assert.ok(record?.source_complete, `${name}/O${level}: ${JSON.stringify(record?.source_failure)}`);
    const emitted = await load(join(output, record.source));
    for (const value of [undefined, null, false, 3]) for (const failure of [undefined, 'first', 'second', 'tail', symbol]) {
     assert.deepEqual(await observe(emitted.run, value, failure), await observe(original.run, value, failure), name);
     ++cases;
    }
    for (const module of [emitted, original]) {
     await assert.rejects(async () => module.run(null), TypeError);
     const [first, get, rest] = await module.run();
     assert.deepEqual([first, get(), rest], [false, false, {}]);
    }
   }
  }
 } finally { rmSync(directory, {recursive: true, force: true}); }
 console.log(JSON.stringify({cases}));
}

if (process.argv[2] === '--private-cell') {
 await checkPrivateRestStores(...process.argv.slice(3));
 process.exit(0);
}
const [old, now, effectful, handler, recoveredEffectful] = await Promise.all(process.argv.slice(2).map(load));
if ('twoDefaults' in old) {
 const marker = {};
 const key = Symbol('rest');
 function observe(run, first, second, fault, effect) {
  const trace = [];
  const source = {};
  for (const [name, value] of [['first', first], ['second', second], ['tail', 8], [key, 9]]) {
   Object.defineProperty(source, name, {enumerable: true, get() {
    assert.equal(this, source);
    trace.push(name);
    if (name === fault) throw marker;
    return value;
   }});
  }
  try {
   return {trace, output: run(source, () => {
    trace.push('default');
    if (fault === 'default') throw marker;
    return effect;
   })};
  }
  catch (error) { assert.equal(error, marker); return {trace, threw: true}; }
 }
 let cases = 0;
 for (const name of ['defaults', 'twoDefaults', 'afterRest', 'loop']) {
  for (const first of [undefined, null, false, 0, 'present']) {
   for (const second of [undefined, 2]) {
    for (const fault of [null, 'first', 'second', 'tail', key]) {
     assert.deepEqual(observe(now[name], first, second, fault), observe(old[name], first, second, fault), name);
     ++cases;
    }
   }
  }
  for (const value of [null, undefined]) {
   for (const module of [old, now]) assert.throws(() => module[name](value), TypeError);
   ++cases;
  }
 }
 function moved(source, effect) {
  const {first, ...rest} = source;
  return [first === undefined ? effect() : first, rest];
 }
 assert.deepEqual(observe(effectful.defaults, undefined, 1, 'tail', 3).trace,
   ['first', 'default', 'second', 'tail']);
 assert.notDeepEqual(observe(moved, undefined, 1, 'tail', 3),
   observe(effectful.defaults, undefined, 1, 'tail', 3));
 for (const first of [undefined, null, false, 0, 'present']) {
  for (const fault of [null, 'first', 'default', 'tail', key]) {
   assert.deepEqual(observe(recoveredEffectful.defaults, first, 1, fault, 3),
    observe(effectful.defaults, first, 1, fault, 3));
   ++cases;
  }
 }
 assert.equal(handler.run({get tail() { throw marker; }}), 7);
 assert.equal(handler.run({first: 2, get tail() { throw marker; }}), 1);
 console.log(JSON.stringify({cases}));
 process.exit(0);
}
if('dynamic' in old){
 function run(module){const trace=[];const source={get a(){trace.push('get:a');return 1;},get b(){trace.push('get:b');return 2;},'undefined':9};const result=module.dynamic(source,()=>{trace.push('hook');return {[Symbol.toPrimitive](hint){trace.push('key:'+hint);return 'a';}};});return {result,trace};}
 assert.deepEqual(run(now),run(old));
 for(const key of ['a','b','undefined','',0,undefined])assert.deepEqual(now.dynamic({a:1,b:2,0:3,undefined:4},()=>key),old.dynamic({a:1,b:2,0:3,undefined:4},()=>key));
 for(const module of [old,now]){let called=false;assert.throws(()=>module.dynamic(null,()=>{called=true;return 'a';}),TypeError);assert.equal(called,false);const marker={error:true};assert.throws(()=>module.dynamic({},()=>{throw marker;}),e=>e===marker);assert.equal(module.dynamic.length,2);}
 console.log(JSON.stringify({cases:13}));process.exit(0);
}
if('wide' in old){
 const text=await readFile(process.argv[2],'utf8');const count=(text.match(/k[0-9]+/g)||[]).length/2;
 function run(module){const trace=[];const input={tail:17};for(let i=0;i<count;++i)Object.defineProperty(input,'k'+i,{enumerable:true,configurable:true,get(){trace.push(i);assert.equal(this,input);return i;}});const result=module.wide(input);assert.deepEqual(trace,Array.from({length:count},(_,i)=>i));return {result,trace};}
 assert.deepEqual(run(now),run(old));for(const input of [null,undefined])for(const module of [old,now])assert.throws(()=>module.wide(input),TypeError);
 console.log(JSON.stringify({cases:5}));process.exit(0);
}
if ('discarded' in old) {
 const marker = {};
 const tail = Symbol('rest tail');
 function observe(module, entry, failure) {
  const events = [];
  const source = {};
  for (const key of ['first', 'second', 'tail', tail]) {
   Object.defineProperty(source, key, {enumerable: true, get() {
    assert.equal(this, source);
    events.push(key);
    if (failure === key) throw marker;
    return key;
   }});
  }
  try {
   return {events, result: module[entry](source)};
  } catch (error) {
   assert.equal(error, marker);
   return {events, threw: true};
  }
 }
 let cases = 0;
 for (const name of ['discarded', 'mixed', 'noResult']) {
  for (const failure of [undefined, 'first', 'second', 'tail', tail]) {
   const expected = observe(old, name, failure);
   assert.deepEqual(observe(now, name, failure), expected, name);
   cases++;
  }
  for (const source of [null, undefined]) {
   for (const module of [old, now]) assert.throws(() => module[name](source), TypeError);
   cases++;
  }
 }
 console.log(JSON.stringify({cases}));process.exit(0);
}
if('f' in old){for(const source of [null,undefined,3,false,'abc',{}, {a:1},Object.create({inherited:2})]){let a,b;try{a=old.f(source);}catch(e){a=e.constructor.name;}try{b=now.f(source);}catch(e){b=e.constructor.name;}assert.deepEqual(b,a);}console.log(JSON.stringify({cases:8}));process.exit(0);}
function exercise(m){
 const results=[],trace=[];const symbol=Symbol.for('rest');
 for(const value of [null,undefined,3,false,'abc',{}, {a:1,b:2,c:3},Object.create({a:2}),{[symbol]:4,a:1}]) {
  for(const name of ['pick','assign','only','computed','copied']) {
   try{const out=m[name](value);results.push([name,out]);}catch(error){results.push([name,error.constructor.name]);}
  }
 }
 for(const throwing of ['', 'a','b','c']) {
  const source={get a(){trace.push('a');if(throwing==='a')throw new RangeError('a');return 1;},get b(){trace.push('b');if(throwing==='b')throw new RangeError('b');return 2;},get c(){trace.push('c');if(throwing==='c')throw new RangeError('c');return 3;}};
  try{results.push(m.pick(source));}catch(error){results.push([error.constructor.name,error.message]);}
 }
 return {results,trace};
}
assert.deepEqual(exercise(now),exercise(old));
for(const marker of [null,undefined,0,Symbol.for('thrown'),{marker:1}])for(const module of [old,now]){let caught=false;try{module.pick({get a(){throw marker;}});}catch(error){caught=true;assert.equal(error,marker);}assert(caught);}
const descriptor=Object.getOwnPropertyDescriptor(now.only({x:1}),'x');assert.deepEqual(descriptor,{value:1,writable:true,enumerable:true,configurable:true});
// These are native-source checks. Ark's Set-vs-define and Proxy unwrap are the
// two V7 differences, explicitly excluded from the Ark equivalence claim.
let setters=0;Object.defineProperty(Object.prototype,'restTrap',{configurable:true,set(){++setters;}});
try{assert.equal(now.only({restTrap:3}).restTrap,3);assert.equal(setters,0);}finally{delete Object.prototype.restTrap;}
console.log(JSON.stringify({cases:57,exclusions:['V7: [[Set]] vs CreateDataProperty','V7: Proxy source unwrap bypasses traps on Ark']}));
