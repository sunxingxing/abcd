// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for several selections inside one member-call argument:
// receiver preserved, callee read before the arguments, every getter in order
// and once, and null/undefined/falsy values at each selection.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const mod = await load(path), out = [], log = [];
  const proxy = (name, target) => new Proxy(target, {get(t, k) { if (typeof k === 'string') log.push(`${name}.${k}`); return t[k]; }});
  const sink = () => proxy('o', {tag: 'sink', m(...a) { log.push(['call', this?.tag, ...a]); return a.length; }});
  const run = (label, f) => {
    log.length = 0; let result;
    try { result = f(); } catch (e) { result = ['throw', e.constructor.name]; }
    out.push([label, JSON.stringify(result ?? null), JSON.stringify(log)]);
  };
  const leaves = [undefined, null, 0, '', 'v', 1, false];
  const holder = (name, v) => [undefined, null].includes(v) ? v : proxy(name, {p: v, q: v, r: v});
  for (const x of leaves) for (const y of leaves) {
    const a = () => holder('a', x), b = () => holder('b', y);
    run('sum', () => mod.sum(sink(), a(), b()));
    run('sum-values', () => mod.sum(sink(), proxy('a', {p: x}), proxy('b', {q: y})));
    run('text', () => mod.text(sink(), a(), y));
    run('text-values', () => mod.text(sink(), proxy('a', {p: x}), y));
    run('either', () => mod.either(sink(), proxy('a', {l: holder('l', x), r: holder('r', y)})));
    run('pair', () => mod.pair(sink(), proxy('a', {p: x, r: y}), b()));
    run('chained', () => mod.chained(sink(), a(), b()));
    run('chained-values', () => mod.chained(sink(), proxy('a', {p: x}), proxy('b', {q: y})));
  }
  run('bad-callee', () => mod.sum({}, null, null));
  run('throwing', () => mod.sum(sink(), {get p() { log.push('boom'); throw new TypeError('p'); }}, null));
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
