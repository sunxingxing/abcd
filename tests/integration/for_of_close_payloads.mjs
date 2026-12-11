// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for abrupt for...of exits that carry a literal or a caught
// value, including exits from a user catch inside the loop body. Iterator steps
// and close are logged; next, return and the body can fail.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const show = value => value instanceof Error ? `${value.name}:${value.message}` : value === undefined ? 'undefined' : value;
const iterable = (log, items, faults) => ({
  [Symbol.iterator]() {
    log.push('open');
    let i = 0;
    const iterator = {
      next() {
        log.push(`next${i}`);
        if (faults.next === i) throw new RangeError('next');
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
const faultSets = [{}, {next: 0}, {next: 1}, {noReturn: true}, {returnThrows: true}, {returnValue: 7}];
const observe = async path => {
  const mod = await load(path);
  const out = [];
  for (const name of Object.keys(mod).sort())
    for (const faults of faultSets) for (const failAt of [-1, 0, 1, 2]) for (const message of ['stop', 'go']) {
      const log = [];
      let calls = 0;
      const visit = value => { log.push(`visit:${value}`); if (calls++ === failAt) throw new TypeError(message); };
      let result;
      try { result = ['value', show(mod[name](visit, iterable(log, ['a', 'b', 'c'], faults)))]; }
      catch (error) { result = ['throw', show(error)]; }
      out.push([name, JSON.stringify(faults), failAt, message, result, log]);
    }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.equal(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
