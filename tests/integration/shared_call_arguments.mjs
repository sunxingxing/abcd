// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = path => import('data:text/javascript;base64,' + Buffer.from(readFileSync(path)).toString('base64'));
const [original, recovered] = await Promise.all(process.argv.slice(2).map(load));
const names = ['before', 'after', 'nested', 'internal', 'compound'];
function run(fn, input, fail, mutate) {
  const events = [], results = [];
  let step = 0, version = 0;
  const token = {};
  const encode = value => results.includes(value) ? ['result', results.indexOf(value)] :
    value === undefined ? ['undefined'] : typeof value === 'number' && Number.isNaN(value) ? ['NaN'] :
    Array.isArray(value) ? value.map(encode) : value;
  function event(name, ...args) {
    events.push([name, ...args.map(encode)]);
    if (++step === fail) throw token;
  }
  const x = input === 'object' ? {[Symbol.toPrimitive](hint) {
    event('coerce', hint); if (mutate) ++version; return 7;
  }} : input;
  const o = new Proxy({}, {get(target, key) {
    event('get', key, version);
    if (key === 'arg') { if (mutate) ++version; return 11; }
    const captured = version;
    return function(...args) {
      event('call', key, this === o, captured, args);
      const result = {get length() { event('length', results.indexOf(result)); if (mutate) ++version; return 3; }};
      results.push(result); return result;
    };
  }});
  try { return {events, result:encode(fn(o, x))}; }
  catch (error) { return {events, error:error === token ? 'injected' : error?.name}; }
}
let cases = 0;
for (const name of names) {
  assert.equal(typeof recovered[name], 'function');
  for (const input of [undefined, null, false, 0, -1, '', 'text', 'object'])
    for (let fail = 0; fail <= 14; ++fail) for (const mutate of [false, true]) {
      assert.deepEqual(run(recovered[name], input, fail, mutate), run(original[name], input, fail, mutate), name);
      ++cases;
    }
}
const mutants = [
  (o,x) => { x=x+1; const r=o.m(x);return [x+r.length,r]; },
  (o,x) => { const m=o.m; x=x+1;const r=m(x);return [x+r.length,r]; },
  (o,x) => { let saved;const r=o.m(saved=x+1);return [x+r.length,r]; },
  (o,x) => { let saved; const sum=saved+o.m(saved=x+1).length;return [sum]; },
];
for (const fn of mutants) assert.notDeepEqual(run(fn,'object',0,true),run(original.before,'object',0,true));
console.log(JSON.stringify({cases,mutants:mutants.length}));
