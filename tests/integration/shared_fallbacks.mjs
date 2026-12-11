// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for `??` whose constant fallback is reused after the
// selection (`(p?.length ?? 0) > 0`): callee/property getters, the nullish
// decision, and the comparison must keep their order and values.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const describe = v => typeof v === 'function' ? 'fn' : typeof v === 'bigint' ? `${v}n` :
    v !== null && typeof v === 'object' ? 'obj' : Number.isNaN(v) ? 'NaN' : v;
const observe = async path => {
  const m = await load(path), out = [], log = [];
  const api = {};
  for (const name of ['f', 'g', 'h'])
    Object.defineProperty(api, name, {get() { log.push(`get ${name}`); return (...a) => (log.push([name, ...a.map(describe)]), name); }});
  const holder = value => value === 'throw' ? {get length() { log.push('length'); throw new Error('length'); }, get n() { throw new Error('n'); }, get size() { throw new Error('size'); }}
      : {get length() { log.push('length'); return value; }, get n() { log.push('n'); return value; }, get size() { log.push('size'); return value; }};
  const values = [undefined, null, 0, -1, 3, '', '2', 2n, 'throw', {valueOf() { log.push('valueOf'); return 4; }}];
  const run = (name, f) => {
    log.length = 0; let result;
    try { result = describe(f()); } catch (e) { result = ['throw', e instanceof TypeError ? 'TypeError' : e.message]; }
    out.push([name, result, log.slice()]);
  };
  for (const v of values) {
    for (const p of [undefined, null, holder(v)]) {
      run('positive', () => m.positive(api, p));
      run('empty', () => m.empty(api, p));
      run('scaled', () => m.scaled(api, p));
      run('stored', () => m.stored({}, p));
    }
    run('plain', () => m.plain(api, v === 'throw' ? undefined : v, 'q'));
    run('same', () => m.same(api, v === 'throw' ? undefined : v, 'q'));
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: original.length}));
