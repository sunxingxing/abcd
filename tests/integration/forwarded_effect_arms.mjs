// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';

const [source, emitted] = process.argv.slice(2);
const load = async path => import(`data:text/javascript;base64,${(await readFile(path)).toString('base64')}`);
const observe = async path => {
  const output = [];
  for (const [name, run] of Object.entries(await load(path))) {
    for (const number of [1, 2, 3]) for (const object of [false, true]) {
      for (const failure of [null, 'resume', 'read min', 'low', 'high', 'conversion 1', 'conversion 2', 'side', 'call']) {
        const trace = [];
        const marker = new RangeError(failure);
        const step = (label, value) => {
          trace.push(label);
          if (label === failure) throw marker;
          return value;
        };
        let version = 'initial';
        const receiver = {get min() {
          step('read min');
          const callee = version;
          return function (arg) {
            trace.push(['min receiver', this === receiver]);
            return step('call', [callee, arg]);
          };
        }};
        let conversions = 0;
        const value = object ? {[Symbol.toPrimitive]() { return step(`conversion ${++conversions}`, number); }} : number;
        const modes = {
          get resume() { return step('resume', 'ready'); },
          get low() { return step('low', 1); },
          get high() { version = 'updated'; return step('high', 2); },
          side(t) { trace.push(['side receiver', this === modes, t === value]); version = 'updated'; step('side'); },
        };
        let result;
        try {
          const observed = await run(receiver, modes, value, 'x', 'y');
          result = observed === marker ? ['caught', true] : ['return', observed];
        } catch (error) { result = ['throw', error === marker, error.name, error.message]; }
        output.push({name, number, object, failure, result, trace});
      }
    }
  }
  return output;
};

const expected = await observe(source);
if (emitted) assert.deepEqual(await observe(emitted), expected);
console.log(JSON.stringify({cases: expected.length, decompiled: Boolean(emitted)}));
