// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for `a ?? b` with an already available fallback in try
// and async functions, where es2abc duplicates the fallback move on both
// nullish paths: receiver preserved, callee read before arguments, falsy values
// kept, caught errors and rejections.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const mod = await load(path), out = [], log = [];
  const sink = () => new Proxy({tag: 'sink', m(...a) { log.push(['call', this?.tag, ...a]); return a; }}, {get(t, k) { if (typeof k === 'string') log.push(`get ${k}`); return t[k]; }});
  const run = async (label, f) => {
    log.length = 0; let result;
    try { result = await f(); } catch (e) { result = ['throw', e instanceof TypeError ? 'TypeError' : e.message]; }
    out.push([label, JSON.stringify(result ?? null), JSON.stringify(log)]);
  };
  const values = [undefined, null, 0, '', false, 'v'];
  for (const a of values) for (const b of [undefined, null, 0, 'w']) {
    await run('sole', () => mod.sole(sink(), a, b));
    await run('second', () => mod.second(sink(), a, b));
    await run('both', () => mod.both(sink(), a, b, 'c'));
    await run('later', () => mod.later(sink(), a, b));
    await run('awaited', () => mod.awaited(sink(), Promise.resolve('p'), a, b));
    await run('assigned', () => mod.assigned(a, b));
  }
  await run('no-method', () => mod.sole({}, 1, 2));
  await run('null-receiver', () => mod.sole(null, 1, 2));
  await run('throwing', () => mod.sole({m() { throw new Error('m'); }}, 1, 2));
  await run('async-throwing', () => mod.later({m() { throw new Error('m'); }}, 1, 2));
  await run('rejected', () => mod.awaited(sink(), Promise.reject(new Error('p')), 1, 2));
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
