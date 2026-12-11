// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for object-literal call arguments whose fields hold
// nested selections (`api.update({x: p?.x || d})`): the callee getter, every
// field-value getter, the literal's contents and the call must keep order.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const describe = v => typeof v === 'function' ? 'fn' : v !== null && typeof v === 'object' ? JSON.stringify(Object.entries(v)) : v;
const observe = async path => {
  const m = await load(path), out = [], log = [];
  const api = {get update() { log.push('get update'); return (...a) => (log.push(['update', ...a.map(describe)]), 'R'); }};
  const traced = (name, value) => value === 'throw' ? {get [name]() { log.push(`get ${name}`); throw new Error(name); }}
      : {get [name]() { log.push(`get ${name}`); return value; }};
  const point = value => value === undefined || value === null ? value : {
    get x() { log.push('get x'); if (value === 'throw') throw new Error('x'); return value; },
    get y() { log.push('get y'); return value; },
    get z() { log.push('get z'); return value; }};
  const values = [undefined, null, 0, '', 'v', 7, 'throw'];
  const run = (name, f) => {
    log.length = 0; let result;
    try { result = describe(f()); } catch (e) { result = ['throw', e.message]; }
    out.push([name, result, log.slice()]);
  };
  for (const v of values) for (const d of ['D', 0]) {
    run('place', () => m.place(api, traced('pos', point(v)), d));
    run('place-missing', () => m.place(api, traced('pos', v === 'throw' ? 'throw' : undefined), d));
    run('fallback', () => m.fallback(api, point(v), d));
    run('mixed', () => m.mixed(api, point(v), d));
    run('chosen', () => m.chosen(api, point(v), d));
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: original.length}));
