// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const [original, recovered] = await Promise.all(process.argv.slice(2).map(load));
const iteratorSymbol = Symbol.iterator;
const originalIterator = Array.prototype[iteratorSymbol];
const failure = new Error('selected evaluation failed');

async function run(program, asynchronous, leftValue, count, fault) {
  const trace = [];
  const event = name => {
    trace.push(name);
    if (name === fault) throw failure;
  };
  const left = {valueOf() { event('compare left'); return leftValue; }};
  const right = {valueOf() { event('compare right'); return 2; }};
  const label = value => value === left ? 'left' : value === right ? 'right' : value;
  const observe = (first, second) => {
    event('observe');
    return [label(first), label(second)];
  };
  Array.prototype[iteratorSymbol] = function () {
    if (this.length !== 2 || this[0] !== right || this[1] !== left)
      return Reflect.apply(originalIterator, this, []);
    event('acquire');
    let index = 0;
    return {
      get next() {
        event('get next');
        const iterator = this;
        return function () {
          assert.equal(this, iterator);
          const at = index++;
          event(`next ${at}`);
          return {
            get done() { event(`done ${at}`); return at >= count; },
            get value() { event(`value ${at}`); return at === 0 ? right : left; },
          };
        };
      },
      get return() {
        event('get return');
        const iterator = this;
        return function () { assert.equal(this, iterator); event('return'); return {}; };
      },
    };
  };
  try {
    const value = asynchronous
      ? await program.swapAfter(() => { event('await'); }, left, right, observe)
      : program.swap(left, right, observe);
    return {value, trace};
  } catch (error) {
    assert.equal(error, failure);
    return {error, trace};
  } finally {
    Array.prototype[iteratorSymbol] = originalIterator;
  }
}

let cases = 0;
for (const asynchronous of [false, true]) for (const left of [1, 3])
  for (const count of [0, 1, 2, 3, 4])
    for (const fault of [undefined, 'await', 'acquire', 'get next', 'next 1', 'done 1', 'value 1', 'get return', 'return']) {
      assert.deepEqual(await run(recovered, asynchronous, left, count, fault),
        await run(original, asynchronous, left, count, fault));
      ++cases;
    }
console.log(JSON.stringify({cases}));
