// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for `= {}` / `= []` defaults in try and async functions:
// function length, omitted/undefined/null/supplied arguments, a fresh literal
// per call (never shared), caught errors and rejections, and a default
// captured by a closure created after an await.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const m = await load(path), out = [];
  const run = async (label, f) => {
    let result;
    try { result = await f(); } catch (e) { result = ['throw', e.constructor.name, e.message]; }
    out.push([label, JSON.stringify(result ?? null), Array.isArray(result) ? result.map(x => Array.isArray(x)) : null]);
  };
  await run('lengths', () => [m.record.length, m.gather.length, m.Loader.load.length, m.Loader.prototype.later.length]);
  const map = {a: 1, get bad() { throw new Error('bad'); }};
  for (const args of [[map, 'a'], [map, 'a', undefined, undefined], [map, 'bad'], [map, 'a', {pre: 1}], [map, 'a', undefined, ['t']], [null, 'a'], [map, 'a', null]])
    await run('record', () => m.record(...args));
  const r1 = m.record(map, 'a'), r2 = m.record(map, 'a');
  await run('record-fresh', () => [r1[0] !== r2[0], r1[1] !== r2[1]]);
  const shared = ['z'];
  for (const args of [[['x', 'y', 'x']], [['x'], shared], [['a', 'b', 'c', 'd']], [['a', 'b'], undefined, {a: true}], [['q'], undefined, undefined, 1], [Promise.reject(new Error('src'))], [null]])
    await run('gather', () => m.gather(...args));
  await run('gather-shared', () => shared);
  for (const fetcher of [async o => ({got: Object.keys(o)}), async () => { throw new Error('net'); }])
    for (const args of [[], [undefined], [{k: 1}]])
      await run('load', () => m.Loader.load(fetcher, ...args));
  const loader = new m.Loader();
  await run('later', () => loader.later(f => f()));
  await run('later-q', () => loader.later(f => f(), [1, 2]));
  await run('later-null', () => loader.later(f => f(), null));
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
