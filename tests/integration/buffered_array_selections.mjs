// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for buffered array literals ([constants..., late]) whose
// late elements are selections, including nested pairs and Map entries:
// element values, getter order, Map contents, and own-definition semantics
// (an Array.prototype index setter must never observe a literal element).
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const m = await load(path), out = [], log = [];
  const traced = fields => new Proxy(fields, {get(t, k) { if (typeof k === 'string') log.push(k); return t[k]; }});
  const show = r => r instanceof Map ? ['Map', [...r.entries()]] : r;
  const run = (label, f) => {
    log.length = 0; let result;
    try { result = show(f()); } catch (e) { result = ['throw', e.message]; }
    out.push([label, JSON.stringify(result), log.slice()]);
  };
  for (const v of [undefined, null, 0, '', 'v']) {
    const o = traced({id: v, token: v, liveId: v, cmd: v === null ? 'c' : v, a: v, b: 'B', c: 'C'});
    run('entry', () => m.entry(o)); run('entries', () => m.entries(o));
    run('headers', () => m.headers(o)); run('tail', () => m.tail(o));
  }
  let hits = 0;
  Object.defineProperty(Array.prototype, '1', {configurable: true, set() { hits++; }, get() { return 'proto'; }});
  Object.defineProperty(Array.prototype, '2', {configurable: true, set() { hits++; }, get() { return 'proto'; }});
  try { run('setter', () => [m.entry({id: 1}), m.entries({id: 2, token: 0}), m.tail({a: 1, b: 2})]); }
  finally { delete Array.prototype[1]; delete Array.prototype[2]; }
  out.push(['hits', hits]);
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
