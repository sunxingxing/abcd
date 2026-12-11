// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const fault = {};
const element = {};
const projection = {};
const originalTag = Object.getOwnPropertyDescriptor(Array.prototype, 'tag');
let cases = 0;

function verify(call, name, available, flag, comparison, stop) {
  const trace = [];
  const hit = (event, result) => {
    trace.push(event);
    if (event === stop) throw fault;
    return result;
  };
  const receiver = {
    get observe() {
      return hit('method', function (arg) {
        assert.equal(this, receiver);
        return hit('call', arg);
      });
    },
  };
  let next = 0;
  const iterator = {
    get next() {
      return hit('next method', function () {
        assert.equal(this, iterator);
        hit('next');
        const done = next++ !== 0;
        return {
          get done() { return hit('done', done); },
          get value() { return hit('value', element); },
        };
      });
    },
  };
  const input = available ? {
    get tag() {
      return hit('condition property', {
        [Symbol.toPrimitive](hint) {
          assert.equal(hint, 'number');
          return hit('coerce', comparison);
        },
      });
    },
    get [Symbol.iterator]() {
      Object.defineProperty(receiver, 'observe', {
        value() { return hit('wrong method'); },
      });
      return hit('iterator property', function () {
        assert.equal(this, input);
        return hit('iterator call', iterator);
      });
    },
  } : null;
  const catches = name !== 'plainProjection' && name !== 'plainElement';
  const guarded = !catches || name === 'guardedArgument';
  const projects = name === 'projectedArgument' || name === 'guardedArgument' || name === 'plainProjection';
  const taken = guarded ? available && comparison > 0 : flag;
  const order = ['method', ...(guarded && available ? ['condition property', 'coerce'] : []),
    ...(taken ? ['iterator property', 'iterator call', 'next method', 'next', 'done', 'value', 'next', 'done'] : []),
    ...(taken && projects ? ['projection'] : []), 'call'];
  let actual;
  let threw = false;
  try {
    Object.defineProperty(Array.prototype, 'tag', {
      configurable: true,
      get() {
        assert.deepEqual(this, [element]);
        return hit('projection', projection);
      },
    });
    actual = call(receiver, input, flag);
  } catch (error) {
    threw = true;
    actual = error;
  } finally {
    if (originalTag) Object.defineProperty(Array.prototype, 'tag', originalTag);
    else delete Array.prototype.tag;
  }
  const failure = order.indexOf(stop);
  assert.deepEqual(trace, failure >= 0 ? order.slice(0, failure + 1) : order);
  assert.equal(threw, failure >= 0 && !catches);
  if (failure >= 0) assert.equal(actual, fault);
  else if (taken && projects) assert.equal(actual, projection);
  else if (taken && name === 'plainElement') assert.equal(actual, element);
  else assert.deepEqual(actual, taken ? [element] : []);
  ++cases;
}

for (const file of process.argv.slice(2)) {
  const api = await import('data:text/javascript;base64,' + readFileSync(file).toString('base64'));
  for (const [name, call] of Object.entries(api)) {
    for (const flag of [false, true]) {
      for (const comparison of [-2, -0, 5, Infinity, NaN]) {
        verify(call, name, true, flag, comparison);
        if ((name !== 'arrayArgument' && name !== 'projectedArgument') || !flag) {
          verify(call, name, false, flag, comparison);
        }
      }
    }
    for (const stop of ['method', 'condition property', 'coerce', 'iterator property', 'iterator call',
      'next method', 'next', 'done', 'value', 'projection', 'call']) {
      verify(call, name, true, true, 2, stop);
      verify(call, name, true, false, -1, stop);
    }
  }
}
console.log(JSON.stringify({decompiled: process.argv.length > 3, cases}));
