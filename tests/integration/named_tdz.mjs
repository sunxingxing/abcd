// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';

const source = execFileSync(process.argv[2], ['--named-tdz-source'], {encoding: 'utf8', timeout: 30000});
const guarded = Function('return (' + source + ')')();
const NativeReferenceError = ReferenceError;
const firstFailure = Symbol('first argument');
const lookupFailure = Symbol('member lookup');
const result = Symbol('result');
const events = [];
const host = {
  get method() {
    events.push('lookup');
    return function(first, value) {
      assert.equal(this, host);
      assert.equal(first, 42);
      events.push('call');
      return value;
    };
  },
};
function first() {
  events.push('first');
  return 42;
}

assert.equal(guarded(false, result, host, first), result);
assert.deepEqual(events.splice(0), ['lookup', 'first', 'call']);
// A private Hole is distinguishable from language undefined.
assert.equal(guarded(false, undefined, host, first), undefined);
assert.deepEqual(events.splice(0), ['lookup', 'first', 'call']);
globalThis.ReferenceError = function() { throw new Error('global constructor must not execute'); };
try {
  assert.throws(() => guarded(true, result, host, first),
    error => error instanceof NativeReferenceError && error.message.includes('result'));
  assert.deepEqual(events.splice(0), ['lookup', 'first']);
  assert.throws(() => guarded(true, result, host, () => { throw firstFailure; }),
    error => error === firstFailure);
  assert.deepEqual(events.splice(0), ['lookup']);
  assert.throws(() => guarded(true, result, {get method() { throw lookupFailure; }}, first),
    error => error === lookupFailure);
  assert.deepEqual(events, []);
} finally {
  globalThis.ReferenceError = NativeReferenceError;
}
