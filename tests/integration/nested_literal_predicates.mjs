// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';

const [source, emitted] = process.argv.slice(2);
const load = async path => import(`data:text/javascript;base64,${(await readFile(path)).toString('base64')}`);
const observe = async path => {
  const observations = [];
  for (const [name, run] of Object.entries(await load(path))) {
    for (const first of [false, true]) for (const test of [false, true]) for (const follow of [false, true]) {
      for (const failure of [null, 'read f', 'first', 'data', 'take', 'spread', 'test', 'follow', 'same', 'other', 'call f']) {
        const trace = [];
        const thrown = new RangeError(failure);
        const step = (label, result) => {
          trace.push(label);
          if (label === failure) throw thrown;
          return result;
        };
        const callee = function (arg) {
          trace.push(['call receiver', this === receiver, arg]);
          return step('call f', arg);
        };
        const receiver = {get f() { return step('read f', callee); }};
        const spread = {get value() { return step('spread', 19); }};
        const values = {
          get first() { return step('first', first); },
          get data() { return step('data', Object.create(null)); },
          get same() { return step('same', 11); },
          get other() { return step('other', 13); },
          take() { trace.push(['take receiver', this === values]); return step('take', spread); },
          test(arg) {
            trace.push(['test receiver', this === values, arg.n, arg.v.length, arg.v[0] === spread]);
            return step('test', test);
          },
          follow() { return step('follow', follow); },
        };
        let result;
        try { result = ['return', run(receiver, values)]; }
        catch (error) { result = ['throw', error === thrown, error.name, error.message]; }
        observations.push({name, first, test, follow, failure, result, trace});
      }
    }
  }
  return observations;
};

const expected = await observe(source);
if (emitted) assert.deepEqual(await observe(emitted), expected);
console.log(JSON.stringify({cases: expected.length, decompiled: Boolean(emitted)}));
