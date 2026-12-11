// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = p => import('data:text/javascript;base64,' + Buffer.from(readFileSync(p)).toString('base64'));
const [original, emitted] = await Promise.all(process.argv.slice(2).map(load));
assert.deepEqual(Object.keys(original), Object.keys(emitted));
async function run(module, form, flagKind, argKind, mode, absent, at, fault) {
  const trace = []; let state = 0;
  const event = (name, value) => { trace.push([name, value]); if (trace.length === at) throw fault; };
  const arg = argKind === 'object' ? {} : argKind;
  const flag = flagKind === 'object' ? {get field() { event('flag field', state); return arg; }} : flagKind;
  const target = {get field() { event('target field', state); return arg; },
    get m() { event('get m', state); return function (v) { assert.equal(this, target); event('m', v); return v; }; }};
  const o = {
    get start() { event('get start', state); return function () {
      assert.equal(this, o); event('start', state); if (mode === 0) return 7;
      const t = {get then() { event('get then', state); return function (resolve, reject) {
        assert.equal(this, t); event('then', state); state = 9; if (mode === 2) reject(fault); else resolve(7);
      }; }}; return t;
    }; },
    get target() { event('get target', state); return absent ? null : target; },
    get arg() { event('get arg', state); return arg; },
    get left() { event('get left', state); return arg; },
    get right() { event('get right', state); return 'right'; },
    get after() { event('get after', state); return function (...args) { assert.equal(this, o); event('after', args); }; }
  };
  const normalize = v => Object.is(v, fault) ? 'fault' : v === arg && argKind === 'object' ? 'argument' :
    v === flag && flagKind === 'object' ? 'flag' : v instanceof Error ? v.name : Array.isArray(v) ? v.map(normalize) : v;
  try { const value = await module[form](o, flag); return {trace: normalize(trace), value: normalize(value)}; }
  catch (e) { if (e instanceof assert.AssertionError) throw e; return {trace: normalize(trace), outer: normalize(e)}; }
}
let cases = 0;
for (const form of Object.keys(original)) for (const flag of [undefined, null, false, 0, '', true, Symbol('flag'), 'object'])
for (const arg of [undefined, null, false, 0, Symbol('arg'), 'object']) for (const mode of [0, 1, 2]) for (const absent of [false, true])
for (let at = 0; at < 24; ++at) for (const fault of [undefined, null, false, 0, Symbol('fault'), {}]) {
  assert.deepEqual(await run(emitted, form, flag, arg, mode, absent, at, fault),
    await run(original, form, flag, arg, mode, absent, at, fault), `${form}/${mode}/${absent}/${at}`);
  ++cases;
}
console.log(JSON.stringify({cases}));
