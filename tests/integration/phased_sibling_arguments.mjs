// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const originalMap = Object.getOwnPropertyDescriptor(globalThis, 'Map');
const fault = {};
const token = {};
let cases = 0;

function verify(call, selection, missingPrompt, value, open, stop) {
  const trace = [];
  const hit = (event, result) => {
    trace.push(event);
    if (stop === event) throw fault;
    return result;
  };
  const receiver = {
    get observe() {
      return hit('method', function (tag, prompt, map) {
        return hit('call', {receiver: this, tag, prompt, map});
      });
    },
  };
  const prompt = missingPrompt ? null : {
    get value() {
      Object.defineProperty(receiver, 'observe', {
        value() { return hit('wrong method'); },
      });
      return hit('prompt', value);
    },
  };
  const replaceBuilder = () => Object.defineProperty(globalThis, 'Map', {
    ...originalMap,
    value: function () { hit('wrong constructor'); },
  });
  const input = selection && open === undefined ? undefined : {
    get open() { replaceBuilder(); return hit('open', open); },
    get counter() {
      replaceBuilder();
      return hit('counter', {get value() { return hit('value', value); }});
    },
  };
  function Build(entries) {
    this.entries = hit('construct', entries);
    this.target = new.target;
  }
  let actual;
  try {
    Object.defineProperty(globalThis, 'Map', {
      configurable: true,
      get() { return hit('lookup', Build); },
    });
    actual = call(receiver, prompt, input);
  } finally {
    Object.defineProperty(globalThis, 'Map', originalMap);
  }
  const later = selection ? (input ? ['open'] : []) : ['counter', 'value'];
  const order = ['method', ...(prompt ? ['prompt'] : []), 'lookup', ...later, 'construct', 'call'];
  const failure = order.indexOf(stop);
  assert.deepEqual(trace, failure >= 0 ? order.slice(0, failure + 1) : order);
  if (failure >= 0) {
    assert.equal(actual, fault);
  } else {
    assert.equal(actual.receiver, receiver);
    assert.equal(actual.tag, 'tag');
    assert.equal(actual.prompt, (prompt ? value : undefined) ?? '');
    assert.equal(actual.map.target, Build);
    assert.equal(Object.getPrototypeOf(actual.map), Build.prototype);
    assert.deepEqual(actual.map.entries, [selection ? ['flag', open ? '1' : '0'] : ['listCount', value]]);
  }
  ++cases;
}

for (const file of process.argv.slice(2)) {
  const api = await import('data:text/javascript;base64,' + readFileSync(file).toString('base64'));
  for (const [call, selection] of [[api.withSelection, true], [api.withCount, false]]) {
    for (const missing of [true, false]) {
      for (const value of [null, undefined, '', false, -0, NaN, token]) {
        for (const open of selection ? [undefined, false, true] : [false]) {
          verify(call, selection, missing, value, open);
        }
      }
    }
    for (const stop of ['method', 'prompt', 'lookup', 'open', 'counter', 'value', 'construct', 'call']) {
      verify(call, selection, false, token, true, stop);
    }
  }
}
console.log(JSON.stringify({decompiled: process.argv.length > 3, cases}));
