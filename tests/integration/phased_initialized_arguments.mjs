// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const [originalPath, emittedPath] = process.argv.slice(2);
let serial = 0;
const load = (path, source) => import('data:text/javascript;base64,' + Buffer.from(
  (source ?? readFileSync(path, 'utf8')) + `\n// ${++serial}`).toString('base64'));
const modes = ['none', 'get', 'call', 'reject', 'thenGet', 'thenCall', 'replace', 'noncallable', 'mutateGet', 'mutateCall', 'mutateGetThrow', 'mutateCallThrow'];
async function observe(path, source) {
  const mod = await load(path, source), observations = [];
  for (const name of ['factory', 'mutable', 'retained', 'pureRetained']) for (let flagIndex = 0; flagIndex < 8; ++flagIndex)
  for (const mode of modes) for (let faultIndex = 0; faultIndex < 6; ++faultIndex) {
    const log = [], left = {}, right = {}, changedLeft = {}, changedRight = {}, faultObject = {};
    const flags = [false, true, 0, '', null, undefined, {}, Symbol('flag')];
    const fault = [undefined, null, 0, 'fault', faultObject, Symbol('fault')][faultIndex];
    const encode = v => v === left ? 'left' : v === right ? 'right' : v === changedLeft ? 'changedLeft' :
      v === changedRight ? 'changedRight' : v === fault ? 'fault' : v instanceof TypeError ? 'TypeError' : String(v);
    let update = () => {};
    const o = {};
    const method = function(value, ...rest) {
      log.push(['call', this === o, encode(value), rest.map(encode)]);
      if (mode === 'call') throw fault;
      if (mode.startsWith('mutateCall')) update(changedLeft, changedRight);
      if (mode === 'mutateCallThrow') throw fault;
      if (name === 'factory' && ['reject', 'thenGet', 'thenCall'].includes(mode)) {
        return Object.defineProperty({}, 'then', {get() {
          log.push('thenGet'); if (mode === 'thenGet') throw fault;
          return function(resolve, reject) {
            log.push('thenCall'); if (mode === 'thenCall') throw fault;
            reject(fault);
          };
        }});
      }
      return value;
    };
    Object.defineProperty(o, 'm', {configurable: true, get() {
      log.push('get');
      if (mode === 'get') throw fault;
      if (mode.startsWith('mutateGet')) update(changedLeft, changedRight);
      if (mode === 'mutateGetThrow') throw fault;
      if (mode === 'replace') Object.defineProperty(o, 'm', {value() { throw new Error('reloaded callee'); }});
      return mode === 'noncallable' ? 1 : method;
    }});
    const fn = mod[name](o, left, right, setter => { update = setter; });
    const result = await fn(flags[flagIndex]);
    const encoded = Object.hasOwn(result, 'error') ? ['error', encode(result.error), ...['a', 'b', 'saved'].filter(k => Object.hasOwn(result, k)).map(k => [k, encode(result[k])])] :
      Object.hasOwn(result, 'value') ? ['value', encode(result.value)] : ['empty'];
    observations.push([name, flagIndex, mode, faultIndex, encoded, log]);
  }

  for (let valueIndex=0;valueIndex<8;++valueIndex) for(let keyIndex=0;keyIndex<4;++keyIndex)
  for(let stage=0;stage<13;++stage) for(let faultIndex=0;faultIndex<4;++faultIndex) {
    const log=[],valueObject={},faultObject={},fault=[undefined,0,'fault',faultObject][faultIndex];
    const keyObject={[Symbol.toPrimitive](){log.push('key-coercion');return 'key';}};
    const values=[undefined,null,0,false,'','value',valueObject,Symbol('value')];
    const keys=['key','a',null,keyObject];
    const encode=v=>v===valueObject?'value-object':v===keyObject?'key-object':v===fault?'fault':typeof v==='symbol'?'symbol':v;
    const touch=(name,point)=>{log.push(name);if(stage===point)throw fault;};
    const data={};
    Object.defineProperty(data,'kn',{get(){touch('kn',1);return keys[keyIndex];}});
    Object.defineProperty(data,'v',{get(){touch('v',2);return values[valueIndex];}});
    Object.defineProperty(data,'ty',{get(){touch('ty',3);return valueIndex%2?'near':null;}});
    const created=[];
    function Item() {
      touch('new',4);created.push(this);
      for(const [i,name] of ['setKname','setKvalue','setType'].entries()) {
        const owner=this;
        Object.defineProperty(this,name,{get(){touch('get:'+name,6+i*2);return function(value){
          log.push(['set',name,this===owner,encode(value)]);if(stage===7+i*2)throw fault;
        };}});
      }
    }
    Object.defineProperty(Item,'TYPE_FAR',{get(){touch('TYPE_FAR',5);return 'far';}});
    const outcome=mod.update([null,data,data],Item,item=>{touch('add',12);log.push(['item',created.indexOf(item)]);});
    observations.push(['update',valueIndex,keyIndex,stage,faultIndex,encode(outcome),log]);
  }
  return observations;
}
const original = await observe(originalPath);
assert.deepEqual(await observe(emittedPath), original);
// Each mutant remains valid JavaScript and breaks an independently observed
// obligation: receiver identity, getter/read order, or selected value identity.
const source = readFileSync(originalPath, 'utf8');
const call = 'o.m(flag ? a : b)';
assert(source.includes(call));
const mutants = [
  '(0, o.m)(flag ? a : b)',
  '(() => { const selected = flag ? a : b; return o.m(selected); })()',
  'o.m(flag ? b : a)',
];
for (const replacement of mutants)
  assert.notDeepEqual(await observe(originalPath, source.replaceAll(call, replacement)), original);
const saved = "const fixed=!value ? '${'+key+'}' : value;";
assert(source.includes(saved));
assert.notDeepEqual(await observe(originalPath, source.replace(saved,
  "const fixed=!(data.v||'') ? '${'+key+'}' : (data.v||'');")), original);
console.log(JSON.stringify({cases: original.length, mutants: mutants.length + 1}));
