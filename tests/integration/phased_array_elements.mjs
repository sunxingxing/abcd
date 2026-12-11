// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const token = {};
const fault = {};
let cases = 0;

for (const path of process.argv.slice(2)) {
  const api = await load(path);
  for (const name of ['direct', 'objects', 'stored', 'guarded']) {
    const direct = name === 'direct';
    const stored = name === 'stored';
    const guarded = name === 'guarded';
    const run = (extra, fallback, stop, checkPrototype = false) => {
      let trace = '';
      let setterHits = 0;
      const read = (key, value) => {
        trace += '/' + key;
        if (stop === key) throw fault;
        return value;
      };
      const receiver = {get fallback() { return read('nested', fallback); }};
      const input = {
        get start() { return read('start', token); },
        get first() { return read('first', 1); },
        get extra() { return read('extra', extra ? receiver : extra); },
        get fallback() { return read('fallback', fallback); },
        get last() { return read('last', 3); },
        get end() { return read('end', token); },
      };
      const forward = value => {
        read('forward');
        if (!stored) return value;
        assert.equal(value.before, token);
        assert.equal(value.after, token);
        return value.list;
      };
      if (checkPrototype) Object.defineProperty(Array.prototype, '1', {
        configurable: true,
        set() { ++setterHits; },
      });
      let result;
      try {
        result = api[name](input, forward);
      } finally {
        if (checkPrototype) delete Array.prototype[1];
      }
      assert.equal(setterHits, 0);
      const inner = direct ? ['fallback'] : guarded ? ['nested'] :
        ['extra', ...(extra ? [stored ? 'fallback' : 'nested'] : [])];
      const keys = [...(stored ? ['start'] : guarded ? ['extra'] : []), 'first', ...inner, 'last',
        ...(stored ? ['end'] : []), 'forward'];
      const stopIndex = keys.indexOf(stop);
      assert.equal(trace, '/' + (stopIndex < 0 ? keys : keys.slice(0, stopIndex + 1)).join('/'));
      if (stopIndex >= 0) assert.equal(result, fault);
      else {
        const middle = stored ? (extra ? fallback : '') : (direct || extra ? fallback : undefined) ?? '';
        const values = [1, middle, 3];
        assert.deepEqual(result, direct ? values : values.map(value => ({value})));
        for (let i = 0; i < values.length; ++i) {
          const descriptor = Object.getOwnPropertyDescriptor(result, String(i));
          assert.deepEqual(descriptor, {value: result[i], enumerable: true, writable: true, configurable: true});
          assert.ok(Object.is(direct ? descriptor.value : descriptor.value.value, values[i]));
        }
      }
      ++cases;
      return result;
    };
    for (const extra of guarded ? [true] : [null, undefined, true])
      for (const fallback of [undefined, null, false, -0, NaN, '', token]) run(extra, fallback, null);
    for (const key of ['start', 'first', 'extra', 'fallback', 'nested', 'last', 'end', 'forward'])
      if (guarded && key === 'extra') {
        assert.throws(() => api[name]({get extra() { throw fault; }}, () => {}), error => error === fault);
        ++cases;
      } else run(true, token, key);
    const a = run(true, token, null, true);
    const b = run(true, token, null, true);
    assert.notEqual(a, b);
    if (!direct) for (let i = 0; i < a.length; ++i) assert.notEqual(a[i], b[i]);
  }
}
console.log(JSON.stringify({cases, decompiled: !!process.argv[3]}));
