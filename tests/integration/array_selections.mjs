// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for array literal elements that are selections (??, ?:,
// ||, &&) stored by indexed own definitions: element values, getter order and
// count, and own-definition semantics (an Array.prototype index setter must
// never observe a literal element).
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const m = await load(path), out = [], log = [];
  const traced = fields => new Proxy(fields, {get(t, k) { if (typeof k === 'string') log.push(k); return t[k]; }});
  const run = (label, f) => {
    log.length = 0; let result;
    try { result = f(); } catch (e) { result = ['throw', e.message]; }
    out.push([label, JSON.stringify(result), Array.isArray(result) ? Object.keys(result) : null, log.slice()]);
  };
  for (const v of [undefined, null, 0, '', 'v', 7])
    for (const w of [undefined, null, false, 'w']) {
      const o = traced({a: v, b: 'B', c: 'C', id: v, x: v, y: w, z: 'Z', w});
      run('pair', () => m.pair(o));
      run('single', () => m.single(o));
      run('choose', () => m.choose(o, p => { log.push('f'); return p === o; }));
      run('many', () => m.many(o));
    }
  let setterHits = 0;
  Object.defineProperty(Array.prototype, '1', {configurable: true, set() { setterHits++; }, get() { return 'proto'; }});
  try { run('setter', () => [m.pair(traced({a: 1, id: null})), m.many(traced({x: 0, y: 1, z: 2, w: 3}))]); }
  finally { delete Array.prototype[1]; }
  out.push(['setter-hits', setterHits]);
  run('throwing', () => m.pair({get a() { throw new Error('a'); }, id: 1}));
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
