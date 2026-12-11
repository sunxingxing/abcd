// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

let cases = 0;
function verify(api, arithmetic, [a, b, c], stop) {
  const trace = [];
  const fault = {};
  const hit = (event, value) => {
    trace.push(event);
    if (stop === event) throw fault;
    return value;
  };
  let readHeld;
  let writeHeld;
  const original = {[Symbol.toPrimitive]() { return hit('coerce', 9); }};
  const replacement = {[Symbol.toPrimitive]() { return hit('wrong capture', 99); }};
  const replace = key => Object.defineProperty(host, key, {
    value() { return hit('reread ' + key); },
  });
  const host = {
    ready(read, write) { readHeld = read; writeHeld = write; },
    get outer() {
      return hit('get outer', function (...args) {
        assert.equal(this, host);
        return hit('call outer', args);
      });
    },
    get inner() {
      if (arithmetic) writeHeld(replacement);
      return hit('get inner', function (...args) {
        assert.equal(this, host);
        assert.deepEqual(args, arithmetic ? ['tag', b ?? 2, c ?? 3] : ['tag', b ?? 2]);
        return hit('call inner', 4);
      });
    },
    get other() {
      return hit('get other', function (value) {
        assert.equal(this, host);
        assert.deepEqual(value, c ?? 3);
        return hit('call other', 7);
      });
    },
    first() { replace('outer'); return hit('fallback first', 1); },
    second() { replace('inner'); return hit('fallback second', 2); },
    third() { replace(arithmetic ? 'inner' : 'other'); return hit('fallback third', 3); },
  };
  const actual = arithmetic ? api.make(original, host)(a, b, c) : api.siblings(host, a, b, c);
  const first = a == null ? ['fallback first'] : [];
  const second = b == null ? ['fallback second'] : [];
  const third = c == null ? ['fallback third'] : [];
  const order = ['get outer', ...first, 'get inner', ...second,
    ...(arithmetic ? [...third, 'call inner', 'coerce'] : ['call inner', 'get other', ...third, 'call other']),
    'call outer'];
  const failure = order.indexOf(stop);
  assert.deepEqual(trace, failure < 0 ? order : order.slice(0, failure + 1));
  if (failure < 0) assert.deepEqual(actual, [a ?? 1, arithmetic ? 13 : 11]);
  else assert.equal(actual, fault);
  if (arithmetic) assert.equal(readHeld(), trace.includes('get inner') ? replacement : original);
  ++cases;
}

for (const file of process.argv.slice(2)) {
  const api = await import('data:text/javascript;base64,' + readFileSync(file).toString('base64'));
  for (const arithmetic of [true, false]) {
    for (const value of [null, undefined, 0, false, '', -0, NaN]) {
      verify(api, arithmetic, [value, null, null]);
      verify(api, arithmetic, [null, value, null]);
      verify(api, arithmetic, [null, null, value]);
    }
    for (const stop of ['get outer', 'fallback first', 'get inner', 'fallback second',
      'fallback third', 'call inner', 'coerce', 'get other', 'call other', 'call outer']) {
      verify(api, arithmetic, [null, null, null], stop);
    }
  }
}
console.log(JSON.stringify({decompiled: process.argv.length > 3, cases}));
