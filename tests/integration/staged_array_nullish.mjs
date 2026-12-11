// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const value = {};
const fault = {};
let cases = 0;

for (const path of process.argv.slice(2)) {
  const api = await load(path);
  for (const name of ['collect', 'construct', 'direct', 'separated']) {
    const direct = name === 'direct';
    const collect = name === 'collect';
    const separated = name === 'separated';
    const run = (primary, fallback, failing, setter = false, choose = true) => {
      const prefix = separated ? (choose ? ['a', 'b', 'c'] : ['a', 'd', 'e']) : collect ? ['again'] : [];
      const keys = [...prefix, 'first', ...(direct ? [] : ['second']), 'primary', 'fallback',
        'last', ...(separated ? ['again'] : []), ...(collect || separated ? ['request'] : [])];
      let trace = '';
      let setterHits = 0;
      const input = {
        get a() { return read('a', choose); },
        get b() { return read('b', true); },
        get c() { return read('c', 7); },
        get d() { return read('d', false); },
        get e() { return read('e', 8); },
        get again() { return read('again', value); },
        get first() { return read('first', 1); },
        get second() { return read('second', 2); },
        get primary() { return read('primary', primary); },
        get fallback() { return read('fallback', fallback); },
        get last() { return read('last', 4); },
      };
      const read = (key, result) => {
        trace += '/' + key;
        if (key === failing) throw fault;
        return result;
      };
      const request = result => {
        read('request');
        if (separated) {
          assert.equal(result.early, choose ? 7 : 8);
          assert.equal(result.end, value);
        } else assert.equal(result.again, value);
        return result.list;
      };
      if (setter) Object.defineProperty(Array.prototype, '1', {
        configurable: true,
        set() { ++setterHits; },
      });
      let result;
      try {
        if (failing) assert.throws(() => api[name](input, request), error => error === fault);
        else result = api[name](input, request);
      } finally {
        if (setter) delete Array.prototype[1];
      }
      assert.equal(setterHits, 0);
      const expectedReads = primary == null ? keys : keys.filter(key => key !== 'fallback');
      const reads = failing ? expectedReads.slice(0, expectedReads.indexOf(failing) + 1) : expectedReads;
      assert.equal(trace, '/' + reads.join('/'));
      if (!failing) {
        const selected = primary ?? fallback ?? '';
        const expected = direct ? [1, selected, 4] :
          [{key: 'a', value: 1}, {key: 'b', value: 2}, {key: 'c', value: selected}, {key: 'd', value: 4}];
        assert.deepEqual(result, expected);
        for (let i = 0; i < expected.length; ++i) {
          assert.deepEqual(Object.getOwnPropertyDescriptor(result, String(i)), {
            value: expected[i], writable: true, enumerable: true, configurable: true,
          });
        }
      }
      ++cases;
      return result;
    };
    for (const primary of [null, undefined, false, -0, NaN, '', value])
      for (const fallback of [null, undefined, 12, false, value]) run(primary, fallback);
    for (const key of ['first', ...(direct ? [] : ['second']), 'primary', 'fallback', 'last'])
      run(undefined, null, key);
    if (collect || separated) for (const key of ['again', 'request']) run(undefined, null, key);
    if (separated) {
      for (const key of ['a', 'b', 'c']) run(undefined, null, key);
      for (const key of [null, 'd', 'e']) run(undefined, null, key, false, false);
    }
    assert.notEqual(run(null, value, null, true), run(null, value, null, true));
  }
}
console.log(JSON.stringify({cases, decompiled: !!process.argv[3]}));
