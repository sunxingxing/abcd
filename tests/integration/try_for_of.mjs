// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for for-of loops inside a try: iterator next/return
// calls, early return closing the iterator, exceptions from the iterable, its
// next, an element or the loop body, and the catch result.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const m = await load(path), out = [], log = [];
  const iterable = (items, failAt = -1, withReturn = true) => ({
    [Symbol.iterator]() {
      let i = 0;
      const it = {next() {
        log.push(`next ${i}`);
        if (i === failAt) throw new Error(`next ${i}`);
        return i < items.length ? {done: false, value: items[i++]} : {done: true, value: undefined};
      }};
      if (withReturn) it.return = () => { log.push('return'); return {}; };
      return it;
    }
  });
  const element = (n, fail) => ({valueOf() { log.push(`valueOf ${n}`); if (fail) throw new Error(`value ${n}`); return n; }});
  const run = (label, f) => {
    log.length = 0; let result;
    try { result = f(); } catch (e) { result = ['throw', e.message]; }
    out.push([label, result, log.slice()]);
  };
  const lists = [[], [1, 2, 3], [4, 5, 6, 7], [2, 9, 4]];
  for (const items of lists) for (const failAt of [-1, 0, 2]) for (const withReturn of [true, false]) {
    run('collect', () => m.collect({codes: iterable(items, failAt, withReturn)}));
    run('sum', () => m.sum(iterable(items, failAt, withReturn), 5));
    run('evens', () => m.evens(iterable(items.map(n => element(n, n === 9)), failAt, withReturn)));
    run('evens-plain', () => m.evens(iterable(items, failAt, withReturn)));
  }
  run('collect-getter', () => m.collect({get codes() { log.push('get codes'); throw new Error('codes'); }}));
  run('collect-null', () => m.collect(null));
  run('sum-array', () => m.sum([1, 2, 3], 10));
  run('sum-badIterator', () => m.sum({[Symbol.iterator]() { log.push('iterator'); throw new Error('iterator'); }}, 10));
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
