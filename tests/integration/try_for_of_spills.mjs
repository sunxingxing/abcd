// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for for...of inside a try whose catch or later code reads
// outer values. Iterators record every protocol step; next, return and the loop
// body can fail, so each path into the user's handler is exercised.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const show = value => {
  if (value instanceof Error) return `${value.name}:${value.message}`;
  if (value === undefined) return 'undefined';
  if (value && typeof value === 'object') return JSON.stringify(value, (k, v) => v instanceof Error ? `${v.name}:${v.message}` : v);
  return value;
};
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
const observe = async path => {
  const mod = await load(path);
  const out = [];
  for (const name of Object.keys(mod).filter(key => typeof mod[key] === 'function').sort())
    for (const faults of faultSets) for (const failAt of [-1, 0, 1, 2, 3]) {
      const log = [];
      let calls = 0;
      const visit = value => {
        log.push(`visit:${show(value)}`);
        if (calls++ === failAt) throw new TypeError('body');
        return `seen:${show(value)}`;
      };
      let result;
      try { result = ['value', show(mod[name](visit, iterable(log, ['a', 'b'], faults)))]; }
      catch (error) { result = ['throw', show(error)]; }
      out.push([name, JSON.stringify(faults), failAt, result, log]);
    }
  return out;
};
const original = await observe(originalPath);
const emitted = await observe(emittedPath);
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: original.length}));
