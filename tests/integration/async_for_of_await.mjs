// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for for...of loops containing await in async functions.
// Iterators record acquisition, next, done/value reads and return; next, return
// and every awaited call can fail, and awaited calls can resolve or reject.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const show = value => value instanceof Error ? `${value.name}:${value.message}` : value === undefined ? 'undefined' : value;
const iterable = (log, items, faults) => ({
  [Symbol.iterator]() {
    log.push('open');
    if (faults.open) throw new RangeError('open');
    let i = 0;
    const iterator = {
      next() {
        log.push(`next${i}`);
        if (faults.next === i) throw new RangeError('next');
        if (faults.badResult === i) return 7;
        const done = i >= items.length;
        const value = items[i++];
        return { get done() { log.push('done'); return done; }, get value() { log.push('value'); return value; } };
      },
    };
    if (!faults.noReturn) iterator.return = () => {
      log.push('return');
      if (faults.returnThrows) throw new RangeError('return');
      return faults.returnValue === undefined ? {} : faults.returnValue;
    };
    return iterator;
  },
});
const faultSets = [{}, {open: true}, {next: 0}, {next: 1}, {badResult: 0}, {badResult: 1}, {noReturn: true}, {returnThrows: true}, {returnValue: 7}];
const modes = ['resolve', 'reject', 'throw'];
const observe = async path => {
  const mod = await load(path);
  const out = [];
  for (const name of Object.keys(mod).sort())
    for (const faults of faultSets) for (const failAt of [-1, 0, 1, 2]) for (const mode of modes) {
      const log = [];
      let calls = 0;
      const m = value => {
        log.push(`m:${value}`);
        if (calls++ === failAt) {
          if (mode === 'throw') throw new TypeError('sync');
          if (mode === 'reject') return Promise.reject(new TypeError('async'));
        }
        return Promise.resolve(value * 2);
      };
      let result;
      try { result = ['value', show(await mod[name](m, iterable(log, [1, 2, 3], faults)))]; }
      catch (error) { result = ['throw', show(error)]; }
      out.push([name, JSON.stringify(faults), failAt, mode, result, log]);
    }
  return out;
};
const original = await observe(originalPath);
const emitted = await observe(emittedPath);
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: original.length}));
