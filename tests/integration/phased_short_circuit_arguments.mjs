// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const error = Symbol('fault');
const tag = Symbol('tag');
const fallback = Symbol('fallback');
const identity = {
  [Symbol.toPrimitive]() { throw new Error('truthiness converted an object'); },
};

function run(call, name, presence, ok, value, stop) {
  const trace = [];
  const step = (event, result) => {
    trace.push(event);
    if (event === stop) throw error;
    return result;
  };
  const receiver = {
    get observe() {
      return step('method', function (marker, left, right) {
        assert.equal(this, receiver);
        assert.equal(marker, tag);
        return step('call', [left, right]);
      });
    },
  };
  const item = {
    get ok() {
      Object.defineProperty(receiver, 'observe', {value: () => step('replaced method')});
      return step('ok', ok);
    },
    get value() { return step('value', value); },
  };
  const input = presence === 'present' ? item : presence === 'null' ? null : undefined;
  const argument = name === 'retainedFallback' ? () => step('fallback', fallback) : fallback;
  const result = call(receiver, input, tag, argument);
  return {trace, result};
}

const load = file => import('data:text/javascript;base64,' + readFileSync(file).toString('base64'));
const source = await load(process.argv[2]);
const emitted = process.argv[3] ? await load(process.argv[3]) : source;
assert.deepEqual(Object.keys(emitted), Object.keys(source));
const values = [undefined, null, false, 0, -0, NaN, '', 'yes', identity];
let cases = 0;
for (const name of Object.keys(source)) {
  for (const ok of values) {
    for (const value of values) {
      const input = ['present', ok, value, undefined];
      assert.deepEqual(run(emitted[name], name, ...input), run(source[name], name, ...input));
      ++cases;
    }
  }
  for (const presence of ['present', 'null', 'undefined']) {
    for (const stop of [undefined, 'fallback', 'method', 'ok', 'value', 'call']) {
      const input = [presence, false, identity, stop];
      assert.deepEqual(run(emitted[name], name, ...input), run(source[name], name, ...input));
      ++cases;
    }
  }
}
console.log(JSON.stringify({decompiled: emitted !== source, cases}));
