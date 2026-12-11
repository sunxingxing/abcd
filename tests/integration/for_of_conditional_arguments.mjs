// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const fault = {};
const closeFault = {};
const context = {};
const selectedValue = {};
const alternatives = [
  undefined, 'outer iterator', 'outer next', 'inner iterator', 'inner next',
  'method', 'tag', 'yes', 'no', 'value', 'coerce', 'second value', 'call',
];

function run(fn, flag, positive, failure, closeThrows) {
  const events = [];
  const step = (event, result) => {
    events.push(event);
    if (event === failure) throw fault;
    return result;
  };
  function iterable(label, elements) {
    let current = 0;
    const iterator = {
      next() {
        assert.equal(this, iterator);
        const done = current === elements.length;
        return step(label + ' next', {done, value: done ? undefined : elements[current++]});
      },
      get return() {
        events.push(label + ' return property');
        return function () {
          assert.equal(this, iterator);
          events.push(label + ' close');
          if (closeThrows) throw closeFault;
          return {};
        };
      },
    };
    return {
      get [Symbol.iterator]() { return step(label + ' iterator', () => iterator); },
    };
  }
  const receiver = {
    get observe() {
      events.push('method');
      if (failure === 'method') throw fault;
      return function (tag, marker, argument) {
        assert.equal(this, receiver);
        assert.equal(tag, 'item');
        assert.equal(marker, context);
        events.push(argument === selectedValue ? 'object argument' : argument);
        step('call');
      };
    },
  };
  let reads = 0;
  const item = {
    get tag() {
      Object.defineProperty(receiver, 'observe', {
        configurable: true,
        get() { return step('wrong method'); },
      });
      return step('tag', 'item');
    },
    get yes() { return step('yes', selectedValue); },
    get no() { return step('no', 'fallback'); },
    get value() {
      return ++reads === 1 ? step('value', {
        [Symbol.toPrimitive](hint) {
          assert.equal(hint, 'number');
          return step('coerce', positive ? 1 : -1);
        },
      }) : step('second value', selectedValue);
    },
  };
  const items = iterable('outer', [iterable('inner', [item])]);
  try {
    return {events, result: fn(receiver, items, flag, context)};
  } catch (error) {
    if (error !== fault && error !== closeFault) throw error;
    return {events, error};
  }
}

const load = file => import('data:text/javascript;base64,' + readFileSync(file).toString('base64'));
const source = await load(process.argv[2]);
const emitted = process.argv[3] ? await load(process.argv[3]) : source;
assert.deepEqual(Object.keys(emitted), Object.keys(source));
let cases = 0;
for (const name of Object.keys(source)) {
  for (const flag of [false, true]) {
    for (const positive of [false, true]) {
      for (const failure of alternatives) {
        for (const closeThrows of [false, true]) {
          const args = [flag, positive, failure, closeThrows];
          assert.deepEqual(run(emitted[name], ...args), run(source[name], ...args));
          ++cases;
        }
      }
    }
  }
}
console.log(JSON.stringify({decompiled: emitted !== source, cases}));
