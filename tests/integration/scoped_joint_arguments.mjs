// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const [original, emitted] = process.argv.slice(2);
let generation = 0;
async function run(path) {
  const text = readFileSync(path, 'utf8') + '\n//' + generation++;
  const mod = await import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
  const results = [];
  for (const name of Object.keys(mod).sort())
  for (const first of ['false', 'true', 'null', 'object'])
  for (const next of ['null', 'undefined', 'object'])
  for (const value of [undefined, null, false, 0, 7])
  for (const mode of ['none', 'callee', 'first', 'second', 'y', 'invoke', 'replace',
      'noncallable', 'z', 'types', 'null-container', 'null-argument']) {
    const log = [];
    const o = {};
    let reads = 0;
    const object = {get y() {
      log.push('y');
      if (mode === 'y') throw new Error('y');
      return value;
    }};
    // Observe identity without enumerating this getter-bearing argument.
    const describe = v => v === object ? ['identity', 'object'] :
      v && typeof v === 'object' ? Object.keys(v).map(k => [k, describe(v[k])]) : v;
    const method = version => ({configurable: true, get() {
      log.push(['callee', version]);
      if (mode === 'callee') throw new Error('callee');
      if (mode === 'noncallable') return 1;
      return function(v) {
        log.push(['invoke', version, this === o, describe(v)]);
        if (mode === 'invoke') throw new Error('invoke');
        return v;
      };
    }});
    Object.defineProperty(o, 'm', method(0));
    Object.defineProperty(o, 'types', {get() {
      log.push('types');
      if (mode === 'types') throw new Error('types');
      return o;
    }});
    const values = {false: false, true: true, null: null, undefined, object};
    const a = {
      get z() {
        log.push('z');
        if (mode === 'z') throw new Error('z');
        return 3;
      },
      get x() {
        ++reads;
        log.push(['x', reads]);
        if (mode === (reads === 1 ? 'first' : 'second')) throw new Error(mode);
        if (mode === 'replace') Object.defineProperty(o, 'm', method(reads));
        return values[reads === 1 ? first : next];
      }
    };
    try {
      results.push({log, result: mod[name](
        mode === 'null-container' ? null : o, mode === 'null-argument' ? null : a)});
    } catch (e) {
      // Native TypeError text embeds compiler-chosen local names. Preserve its
      // type and effect trace; compare explicit thrown messages exactly.
      results.push({log, error: e instanceof TypeError ? [e.name] : [e.name, e.message]});
    }
  }
  return results;
}
const expected = await run(original), actual = await run(emitted);
assert.deepEqual(actual, expected);
console.log(JSON.stringify({cases: expected.length, passed: true}));
