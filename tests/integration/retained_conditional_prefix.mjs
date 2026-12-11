// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const fault = Symbol('fault');
const initial = Symbol('input');
const result = Symbol('result');
const fallback = Symbol('retained fallback');

function exercise(report, kind, refresh, failure) {
  const trace = [];
  const step = (event, value) => {
    trace.push(event);
    if (event === failure) throw fault;
    return value;
  };
  const resetValue = {
    [Symbol.toPrimitive](hint) {
      assert.equal(hint, 'default');
      return step('fallback conversion', 'fallback');
    },
  };
  const tag = {
    [Symbol.toPrimitive](hint) {
      assert.equal(hint, 'default');
      return step('tag conversion', 'tag');
    },
  };
  const item = {
    get tag() {
      Object.defineProperty(receiver, 'observe', {value: () => step('replaced method')});
      return step('tag', tag);
    },
  };
  const values = {null: null, undefined: undefined, item, zero: 0};
  const read = input => {
    assert.equal(input, initial);
    return step('read', values[kind]);
  };
  const receiver = {
    get observe() {
      return step('method', function (key, text) {
        assert.equal(this, receiver);
        assert.equal(key, 'context');
        trace.push(text);
        return step('call', result);
      });
    },
  };
  const provider = {
    reset() {
      assert.equal(this, provider);
      return step('reset', resetValue);
    },
    get receiver() {
      return step('receiver', receiver);
    },
  };
  const actual = report(initial, read, provider, refresh);
  if (!Array.isArray(actual)) return {trace, result: actual};
  return {trace, error: actual[0], snapshot: actual[1] === resetValue ? fallback : actual[1]};
}

const load = file => import('data:text/javascript;base64,' + readFileSync(file).toString('base64'));
const {report: source} = await load(process.argv[2]);
const {report: emitted} = process.argv[3] ? await load(process.argv[3]) : {report: source};
let cases = 0;
for (const kind of ['null', 'undefined', 'item', 'zero']) {
  for (const refresh of [false, true]) {
    for (const failure of [undefined, 'read', 'reset', 'receiver', 'method', 'tag',
      'tag conversion', 'fallback conversion', 'call']) {
      const args = [kind, refresh, failure];
      assert.deepEqual(exercise(emitted, ...args), exercise(source, ...args));
      ++cases;
    }
  }
}
console.log(JSON.stringify({decompiled: source !== emitted, cases}));
