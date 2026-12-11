// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';

const iteratorKey = Symbol.iterator;
const invoke = Reflect.apply;
const OriginalTypeError = TypeError;
const objectError = 'Inner return result is not object';
const isObject = value => value !== null && (typeof value === 'object' || typeof value === 'function');

// Test host for the two documented Ark operations. Capture its primitives
// before the tests mutate public realm properties.
function acquire(value) {
  const method = value[iteratorKey];
  return typeof method === 'function' ? invoke(method, value, []) : method;
}
function checkObject(value) {
  if (!isObject(value)) throw new OriginalTypeError(objectError);
}

const lines = execFileSync(process.argv[2], ['--hosted-iterator'], {encoding: 'utf8'}).trim().split('\n');
const units = lines.map(line => JSON.parse(line));
assert.equal(units.length, 2);
let cases = 0;
for (const {source, check} of units) {
  const run = Function('arkAcquireIterator', 'arkCheckObject', `return class Fixture { ${source} };`)
    (acquire, checkObject).prototype.run;
  const marker = {};
  const value = {};
  const values = [undefined, null, -0, 3, false, 1n, Symbol('value'), {}, () => {}];
  for (const exact of values) {
    for (const callable of [false, true]) {
      // Callable values used as data have to be returned by the method.
      if (!callable && typeof exact === 'function') continue;
      for (const fault of [null, 'read', ...(callable ? ['invoke'] : [])]) {
        const events = [];
        Object.defineProperty(value, iteratorKey, {configurable: true, get() {
          events.push(['read', this]);
          if (fault === 'read') throw marker;
          if (!callable) return exact;
          return function (...args) {
            events.push(['invoke', this, args.length]);
            if (fault === 'invoke') throw marker;
            return exact;
          };
        }});
        const oldSymbol = globalThis.Symbol;
        const oldApply = Reflect.apply;
        let result;
        try {
          globalThis.Symbol = {};
          Reflect.apply = () => { throw new Error('public binding used'); };
          result = run(value);
        } finally {
          globalThis.Symbol = oldSymbol;
          Reflect.apply = oldApply;
        }
        const expected = [['read', value]];
        if (callable && fault !== 'read') expected.push(['invoke', value, 0]);
        assert.deepEqual(events, expected);
        for (const [, receiver] of events) assert.equal(receiver, value);
        if (fault) assert.equal(result, marker);
        else if (check && !isObject(exact)) {
          assert.ok(result instanceof OriginalTypeError);
          assert.equal(result.message, objectError);
        } else assert.equal(result, exact);
        ++cases;
      }
    }
  }
}
console.log(JSON.stringify({cases}));
