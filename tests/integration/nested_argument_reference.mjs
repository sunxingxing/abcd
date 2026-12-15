// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const emitted = process.argv[3] && await load(process.argv[3]);

async function observe(module, name, absent, fail) {
  const log = [];
  const fault = {};
  const step = event => {
    log.push(event);
    if (event === fail) throw fault;
  };
  const sink = absent === 'sink' ? null : {
    get put() {
      step('lookup');
      return function(value) {
        step('put');
        return [this === sink, value];
      };
    }
  };
  const row = {
    get amount() {
      step('amount');
      return {[Symbol.toPrimitive](hint) { step(hint); return '17'; }};
    }
  };
  const entry = absent === 'entry' ? null : {
    get row() {
      step('row');
      Object.defineProperty(sink, 'put', {value() { step('late lookup'); }});
      return absent === 'row' ? undefined : row;
    }
  };
  const source = {get entry() { step('entry'); return entry; }};
  const result = name === 'deferred' ? await module.deferred(sink, entry)() : module[name](sink, source);
  return {log, result: result === fault ? 'caught' : result instanceof TypeError ? 'type error' : result};
}

let cases = 0;
for (const name of ['project', 'deferred', 'continuous']) {
  for (const absent of [null, 'sink', 'entry', 'row']) {
    for (const fail of [null, 'lookup', 'entry', 'row', 'amount', 'number', 'string', 'put']) {
      const expected = await observe(original, name, absent, fail);
      if (absent === 'sink') assert.deepEqual(expected, {log: [], result: undefined});
      if (!fail && !absent) assert.deepEqual(expected.result, [true, name === 'deferred' ? '17' : 17]);
      if (!fail && absent === 'entry') {
        assert.deepEqual(expected.result, name === 'continuous' ? [true, NaN] : 'type error');
      }
      if (emitted) assert.deepEqual(await observe(emitted, name, absent, fail), expected);
      ++cases;
    }
  }
}
console.log(JSON.stringify({cases, decompiled: Boolean(emitted)}));
