// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = p => import('data:text/javascript;base64,' + Buffer.from(readFileSync(p)).toString('base64'));
const [original, emitted] = await Promise.all(process.argv.slice(2).map(load));
assert.deepEqual(Object.keys(original), Object.keys(emitted));
async function run(module, form, arg, mode, at, fault) {
  const trace = []; let state = 0;
  const event = (name, value) => { trace.push([name, value]); if (trace.length === at) throw fault; };
  const argument = arg === 'object' ? {[Symbol.toPrimitive](hint) { event('coercion', hint); return -1; }} : arg;
  const target = {get m() { event('get m', state); return function (...args) { assert.equal(this, target); event('m', args); return args.at(-1); }; }};
  const outer = {get m() { event('get outer m', state); return function (v) { assert.equal(this, outer); event('outer m', v); return v; }; }};
  const o = {
    get start() { event('get start', state); return function () {
      assert.equal(this, o); event('start', state); if (mode === 0) return 7;
      const t = {get then() { event('get then', state); return function (resolve, reject) {
        assert.equal(this, t); event('then', state); state = 9; if (mode === 2) reject(fault); else resolve(7);
      }; }}; return t;
    }; },
    get target() { event('get target', state); return target; },
    get outer() { event('get outer', state); return outer; },
    get arg() { event('get arg', state); return argument; },
    get fallback() { event('get fallback', state); return 'fallback'; },
    get before() { event('get before', state); return function () { assert.equal(this, o); event('before', state); return 4; }; },
    get after() { event('get after', state); return function (v) { assert.equal(this, o); event('after', v); }; }
  };
  const normalize = v => Object.is(v, fault) ? 'fault' : v === argument && arg === 'object' ? 'argument' :
    v instanceof Error ? v.name : Array.isArray(v) ? v.map(normalize) : v;
  try { const value = await module[form](o); return {trace: normalize(trace), value: normalize(value)}; }
  catch (e) { if (e instanceof assert.AssertionError) throw e; return {trace: normalize(trace), outer: normalize(e)}; }
}
let cases = 0;
for (const form of Object.keys(original)) for (const arg of [undefined, null, false, 0, -1, 1, '', 'text', Symbol('arg'), 'object'])
for (const mode of [0, 1, 2]) for (let at = 0; at < 24; ++at) for (const fault of [undefined, null, false, 0, Symbol('fault'), {}]) {
  assert.deepEqual(await run(emitted, form, arg, mode, at, fault), await run(original, form, arg, mode, at, fault), `${form}/${mode}/${at}`);
  ++cases;
}
console.log(JSON.stringify({cases}));
