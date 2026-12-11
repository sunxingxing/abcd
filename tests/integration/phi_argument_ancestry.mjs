// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const [original, emitted] = process.argv.slice(2);
let generation = 0;
async function run(path) {
  const source = readFileSync(path, 'utf8') + '\n//' + generation++;
  const {f} = await import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'));
  const results = [];
  for (const first of [1, 2])
  for (const second of [1, 2])
  for (const kind of ['undefined', 'null', 'object'])
  for (const inner of ['undefined', 'null', 'object'])
  for (const number of [undefined, null, false, 0, -7, 11, NaN])
  for (const failure of ['none', 'callee', 'mode1', 'mode2', 'value1', 'value2',
      'x', 'y', 'convert', 'invoke', 'replace', 'noncallable']) {
    const log = [];
    const o = {};
    const method = version => ({configurable: true, get() {
      log.push(['callee', version]);
      if (failure === 'callee') throw new Error('callee');
      if (failure === 'noncallable') return 1;
      return function(v) {
        log.push(['invoke', version, this === o, v]);
        if (failure === 'invoke') throw new Error('invoke');
        return v;
      };
    }});
    Object.defineProperty(o, 'm', method(0));
    let modes = 0, values = 0;
    const s = {get mode() {
      ++modes; log.push(['mode', modes]);
      if (failure === 'mode'+modes) throw new Error('mode'+modes);
      if (failure === 'replace') Object.defineProperty(o, 'm', method(modes));
      return modes === 1 ? first : second;
    }};
    const converted = {valueOf() {
      log.push('convert');
      if (failure === 'convert') throw new Error('convert');
      return number;
    }};
    const coordinate = {};
    for (const key of ['x', 'y']) Object.defineProperty(coordinate, key, {get() {
      log.push(key);
      if (failure === key) throw new Error(key);
      // Include coercion effects as well as nullish/falsy primitive results.
      return failure === 'convert' ? converted : number;
    }});
    const object = {get value() {
      ++values; log.push(['value', values]);
      if (failure === 'value'+values) throw new Error('value'+values);
      return inner === 'object' ? coordinate : inner === 'null' ? null : undefined;
    }};
    const a = kind === 'object' ? object : kind === 'null' ? null : undefined;
    try { results.push({log, result: f(o, s, a)}); }
    catch (error) {
      results.push({log, error: error instanceof TypeError ? [error.name] : [error.name, error.message]});
    }
  }
  return results;
}
const expected = await run(original), actual = await run(emitted);
assert.deepEqual(actual, expected);
console.log(JSON.stringify({cases: expected.length, passed: true}));
