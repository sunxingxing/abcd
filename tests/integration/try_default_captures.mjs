// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for literal parameter defaults in try/async functions
// whose body then reads an enclosing environment (a captured variable or the
// class binding): function length, omitted/undefined/null/supplied arguments,
// captured state updates, and caught errors.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const m = await load(path), out = [], log = [];
  const run = async (label, f) => {
    log.length = 0; let result;
    try { result = await f(); } catch (e) { result = ['throw', e.message]; }
    out.push([label, JSON.stringify(result ?? null), log.slice()]);
  };
  const store = {push(x) { log.push(['push', x]); }, flush() { log.push('flush'); }};
  const bad = {push() { throw new Error('push'); }, flush() { throw new Error('flush'); }};
  for (const p of [null, {tag: 't'}, {get tag() { throw new Error('tag'); }}]) {
    const put = m.outer(p);
    await run('length', () => put.length);
    for (const args of [[], [1], [1, undefined], [1, null], [1, 0], [1, 'x', 2]]) await run('put', () => put(...args));
  }
  await run('prefs-length', () => m.Prefs.put.length);
  for (const s of [undefined, store, bad]) {
    m.Prefs.store = s;
    for (const args of [['k'], ['k', 1], ['k', 1, undefined], ['k', 1, true], ['k', 1, 0], ['k', 1, null]])
      await run('prefs', () => m.Prefs.put(...args));
  }
  const step = m.counter(10);
  await run('step-length', () => step.length);
  for (const args of [[], [undefined], [5], [null], ['s'], [-3]]) await run('step', () => step(...args));
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
