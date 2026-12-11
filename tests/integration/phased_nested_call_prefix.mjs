// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const fault = {};
const token = {};
const resultToken = {};
let cases = 0;

function verify(api, name, missingInput, firstValue, secondValue, stop) {
  const trace = [];
  const hit = (event, result) => {
    trace.push(event);
    if (stop === event) throw fault;
    return result;
  };
  const replace = (object, property) => Object.defineProperty(object, property, {
    value() { return hit('unexpected reread'); },
  });
  const receiver = {
    get observe() {
      return hit('outer get', function (...args) {
        assert.equal(this, receiver);
        return hit('outer call', args);
      });
    },
  };
  const first = {
    get lookup() {
      replace(receiver, 'observe');
      return hit('first get', function (input) {
        assert.equal(this, first);
        assert.equal(input, name === 'deep' ? (secondValue ?? '') : missingInput ? undefined : token);
        return hit('first call', firstValue);
      });
    },
  };
  const second = {
    get lookup() {
      if (name === 'deep') replace(first, 'lookup');
      return hit('second get', function (input) {
        assert.equal(this, second);
        assert.equal(input, missingInput ? undefined : token);
        return hit('second call', secondValue);
      });
    },
  };
  const input = missingInput ? null : {
    get id() { replace(first, 'lookup'); return hit('first input', token); },
    get first() { replace(first, 'lookup'); return hit('first input', token); },
    get second() { replace(second, 'lookup'); return hit('second input', token); },
  };
  const firstInput = input ? ['first input'] : [];
  const secondInput = input ? ['second input'] : [];
  const firstCall = ['first get', ...firstInput, 'first call'];
  const secondCall = ['second get', ...secondInput, 'second call'];
  const order = ['outer get',
    ...(name === 'deep' ? ['first get', ...secondCall, 'first call'] : firstCall),
    ...(name === 'ordered' ? secondCall : []),
    'outer call',
  ];
  const actual = name === 'nest'
    ? api.nest(receiver, first, input)
    : api[name](receiver, first, second, input);
  const failure = order.indexOf(stop);
  assert.deepEqual(trace, failure >= 0 ? order.slice(0, failure + 1) : order);
  if (failure >= 0) assert.equal(actual, fault);
  else assert.deepEqual(actual, name === 'ordered' ? [firstValue ?? '', secondValue ?? ''] : [firstValue ?? '']);
  ++cases;
}

for (const file of process.argv.slice(2)) {
  const api = await import('data:text/javascript;base64,' + readFileSync(file).toString('base64'));
  for (const name of ['nest', 'ordered', 'deep']) {
    for (const missingInput of [true, false]) {
      for (const value of [null, undefined, '', false, -0, NaN, resultToken]) {
        verify(api, name, missingInput, value, resultToken);
        if (name !== 'nest') verify(api, name, missingInput, resultToken, value);
      }
    }
    for (const stop of ['outer get', 'first get', 'first input', 'first call',
      'second get', 'second input', 'second call', 'outer call']) {
      verify(api, name, false, null, resultToken, stop);
    }
  }
}
console.log(JSON.stringify({decompiled: process.argv.length > 3, cases}));
