// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for ISFALSE-tested logical selections: results, the
// short-circuit order of every read and call, and thrown errors.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const inputs = () => {
  const log = [];
  const traced = (label, target) => new Proxy(target, {get(t, k, r) {
    if (typeof k === 'symbol') return Reflect.get(t, k, r);
    log.push(`${label}.${String(k)}`); if (t.fail === k) throw new Error(`${label}.${String(k)}`); return Reflect.get(t, k, r);
  }});
  const y = {m(v) { log.push(['m', v]); return v > 0; }};
  const cases = [];
  for (const q of [undefined, 'k', '']) for (const p of [undefined, 'http', 'x']) for (const x of [0, 1])
    cases.push([traced('o', {k: q === 'k' ? 1 : 0, flag: p === 'x', z: x}),
                traced('a', {q, p, x, d: traced('d', {k: p === 'http'}), y: traced('y', y)})]);
  cases.push([traced('o', {}), traced('a', {q: 'k', fail: 'd'})], [traced('o', {fail: 'z'}), traced('a', {x: 0})]);
  return {log, cases};
};
const observe = async path => {
  const m = await load(path), out = {};
  for (const name of Object.keys(m).sort()) {
    const {log, cases} = inputs(); out[name] = [];
    for (const args of cases) {
      log.length = 0; let result;
      try { result = ['ok', m[name](...args)]; } catch (e) { result = ['throw', e.constructor === Error ? e.message : e.constructor.name]; }
      out[name].push([result, log.slice()]);
    }
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: Object.values(original).reduce((n, v) => n + v.length, 0)}));
