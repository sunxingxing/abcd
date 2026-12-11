// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';

const [source, emitted] = process.argv.slice(2);
const load = async path => import(`data:text/javascript;base64,${(await readFile(path)).toString('base64')}`);
const observe = async path => {
  const results = [];
  const functions = await load(path);
  for (const [name, run] of Object.entries(functions)) {
    for (const value of ['', 'same', 'different', null, 0]) {
      for (const failure of [null, 'await', 'first', 'left', 'holder', 'right', 'callee', 'call', 'write', 'result']) {
        const trace = [];
        const step = (label, result) => {
          trace.push(label);
          if (label === failure) throw new RangeError(label);
          return result;
        };
        let stored;
        const receiver = {
          set result(next) { step('write', next); stored = next; },
          get result() { return step('result', stored); },
        };
        const values = {
          get first() { return step('first', value === 'same' || value === 0); },
          get left() { return step('left', 'same'); },
          get holder() { return step('holder', this); },
          get right() { return step('right', 'same'); },
          get rightCall() {
            return step('callee', function () {
              trace.push(['receiver', this === values]);
              return step('call', 'same');
            });
          },
        };
        const input = run.constructor.name === 'AsyncFunction'
            ? {then(resolve) { resolve(step('await', value)); }} : value;
        let result;
        try { result = ['return', await run(receiver, values, input)]; }
        catch (error) { result = ['throw', error.name, error.message]; }
        results.push({name, value, failure, result, stored, trace});
      }
    }
  }
  return results;
};

const expected = await observe(source);
if (emitted) assert.deepEqual(await observe(emitted), expected);
console.log(JSON.stringify({cases: expected.length, decompiled: Boolean(emitted)}));
