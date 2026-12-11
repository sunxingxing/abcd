// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

const load = file => import('data:text/javascript;base64,' + readFileSync(file).toString('base64'));
const original = await load(process.argv[2]);
const emitted = process.argv[3] ? await load(process.argv[3]) : undefined;
const key = Symbol('tracked property');

async function observe(program, operation, options, abort) {
  const trace = [];
  const fault = {};
  const touch = (...event) => {
    trace.push(event);
    if (trace.length === abort) throw fault;
  };
  const replacement = () => { touch('unexpected replacement'); };
  const context = { get [key]() {
    touch('read method');
    if (options.value === 'missing') return undefined;
    if (options.value === 'null') return null;
    if (options.value === 'bad') return 0;
    return function(first, second) {
      touch('invoke method', this === context, first, second);
      return first + second;
    };
  }};
  const owner = {
    get before() { touch('read before'); return function() { touch('before', this === owner); }; },
    get receive() {
      touch('read receive');
      return function(value) { touch('receive', this === owner, value); };
    },
    get first() {
      touch('first');
      Object.defineProperty(context, key, {value: replacement});
      if (operation !== 'arithmetic') Object.defineProperty(owner, 'receive', {value: replacement});
      return 15;
    },
    get second() { touch('second'); return 2; },
    get context() { touch('read context'); return options.base ? context : null; },
    get after() {
      touch('read after');
      return function(state) { touch('after', this === owner, state); return state; };
    },
  };
  const result = error => {
    if (error === fault) return {trace, fault: true};
    if (error instanceof TypeError) return {trace, invalidCall: true};
    throw error;
  };
  try {
    const value = await program[operation](owner, key);
    if (value === fault || value instanceof TypeError) return result(value);
    return {trace, value};
  } catch (error) { return result(error); }
}

let cases = 0;
for (const operation of ['method', 'base', 'arithmetic']) for (const base of [false, true]) {
  for (const value of ['missing', 'null', 'bad', 'callable']) {
    const options = {base, value};
    const expected = await observe(original, operation, options, 0);
    const names = expected.trace.map(event => event[0]);
    if (operation === 'arithmetic') {
      if (names.includes('read receive')) assert.ok(names.indexOf('read context') < names.indexOf('read receive'));
    } else assert.ok(names.indexOf('read receive') < names.indexOf('read context'));
    assert.equal(names.includes('first'), base && (operation === 'base' || value === 'bad' || value === 'callable'));
    assert.equal(names.includes('invoke method'), base && value === 'callable');
    assert.ok(!names.includes('unexpected replacement'));
    if (emitted) assert.deepEqual(await observe(emitted, operation, options, 0), expected);
    ++cases;
    for (let n = 1; n <= expected.trace.length; ++n) {
      const stopped = {trace: expected.trace.slice(0, n), fault: true};
      assert.deepEqual(await observe(original, operation, options, n), stopped);
      if (emitted) assert.deepEqual(await observe(emitted, operation, options, n), stopped);
      ++cases;
    }
  }
}
console.log(JSON.stringify({cases, decompiled:Boolean(emitted)}));
