// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = path => import('data:text/javascript;base64,' + Buffer.from(readFileSync(path)).toString('base64'));
const [original, recovered] = await Promise.all(process.argv.slice(2).map(load));
const names = ['array', 'nested', 'object', 'effects'];
const flags = [false, true, null, undefined, 0, 1, '', 'flag'];
function run(fn, flag, input, fail, mutate) {
  let version = 0, step = 0;
  const events = [];
  const special = {[Symbol.toPrimitive]() { event('coerce'); return 'object'; }};
  const x = input === 'object' ? special : input;
  const encode = value => value === special ? ['identity'] : value === undefined ? ['undefined'] :
    Array.isArray(value) ? value.map(encode) : value && typeof value === 'object' ?
      Object.fromEntries(Object.entries(value).map(([k,v]) => [k, encode(v)])) : value;
  function event(name, ...args) {
    events.push([name, ...args.map(encode)]);
    if (++step === fail) throw 'fault';
  }
  const o = {get m() {
    event('get', version);
    const captured = version;
    return function(...args) { event('call', this === o, captured, args); return args; };
  }};
  const wrap = value => { event('wrap', value); if (mutate) ++version; return {wrapped:value}; };
  const later = value => { event('later', value); if (mutate) ++version; return {later:value}; };
  try { return {events, result:encode(fn(o, flag, x, wrap, later))}; }
  catch (error) { return {events, error}; }
}
let cases = 0;
for (const name of names) {
  assert.equal(typeof recovered[name], 'function');
  for (const flag of flags) for (const input of [undefined, null, false, 0, '', 'text', 'object'])
    for (let fail=0; fail<=12; ++fail) for (const mutate of [false,true]) {
      assert.deepEqual(run(recovered[name],flag,input,fail,mutate),run(original[name],flag,input,fail,mutate),name);
      ++cases;
    }
}
const mutants = [
  (o,f,x,w,l) => { const a=f?w([x]):x,b=l(x);return o.m(a,b); },
  (o,f,x,w,l) => { const m=o.m;const a=f?w([x]):x,b=l(x);return m(a,b); },
  (o,f,x,w,l) => o.m(f?w(x):x,l(x)),
  (o,f,x,w,l) => { const m=o.m,b=l(x),a=f?w([x]):x;return Reflect.apply(m,o,[a,b]); },
];
for (const fn of mutants) assert.notDeepEqual(run(fn,true,'object',0,true),run(original.array,true,'object',0,true));
console.log(JSON.stringify({cases,mutants:mutants.length}));
