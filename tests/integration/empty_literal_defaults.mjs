// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for `= {}` / `= []` parameter defaults: function length,
// omitted/undefined/null/supplied arguments, a fresh object per evaluation
// (identity is never shared between calls), later defaults reading them, and
// constructor/method/arrow forms.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const m = await load(path), out = [];
  const run = (label, f) => {
    let result;
    try { result = f(); } catch (e) { result = ['throw', e.constructor.name]; }
    out.push([label, JSON.stringify(result ?? null)]);
  };
  run('lengths', () => [m.collect.length, m.options.length, m.Store.length, m.Store.prototype.put.length, m.fresh.length]);
  const shared = [];
  for (const args of [['a'], ['a', undefined], ['a', shared], ['a', shared, {a: true}], ['b', null], ['c', undefined, undefined]])
    run('collect', () => m.collect(...args));
  run('collect-shared', () => shared);
  for (const args of [['n'], ['n', {flag: 1, level: 3}], ['n', undefined, ['x', 'y']], ['n', {level: 2}, undefined, 9], ['n', null], ['n', {}, null]])
    run('options', () => m.options(...args));
  run('fresh-identity', () => [m.fresh() !== m.fresh(), m.collect('z') !== m.collect('z'), Object.keys(m.fresh())]);
  const s = new m.Store(1);
  run('store', () => [s.id, s.meta, s.put('k', 2), s.put('j', 3, {pre: 1}), s.meta, new m.Store(2).meta !== s.meta]);
  run('store-null', () => new m.Store(3, null).put('x', 1));
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
