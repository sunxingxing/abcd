// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const [source, emitted] = process.argv.slice(2);
const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));

async function observe(api, name, mode, failure, replace) {
  const trace = [];
  function record(event) {
    trace.push(event);
    if (event === failure) throw new Error(event);
  }
  const target = { get run() {
    record('reference');
    return function(prefix, values) {
      trace.push(['receiver', this === target]);
      record('invoke');
      return [prefix, values];
    };
  }};
  const input = {
    get prefix() { record('prefix'); return 8; },
    get items() {
      record('items');
      if (replace) Object.defineProperty(target, 'run', { value() { throw new Error('replacement'); } });
      let value = { [Symbol.iterator]() {
        record('iterator');
        let at = 0;
        return { next() {
          record('next');
          return at++ < 2 ? { value: at, done: false } : { done: true };
        } };
      } };
      if (mode === 'null') value = null;
      if (mode === 'undefined') value = undefined;
      if (mode === 'string') value = 'abc';
      if (name === 'suspended') return { then(resolve, reject) {
        try { record('resume'); resolve(value); }
        catch (error) { reject(error); }
      } };
      return value;
    }
  };
  try {
    const result = name === 'returned' ? api[name](input) : api[name](target, input);
    return [await result, trace];
  } catch (error) {
    return [[error.name, error.message], trace];
  }
}

const original = await load(source);
const recovered = emitted ? await load(emitted) : undefined;
let cases = 0;
for (const name of ['forward', 'returned', 'suspended'])
  for (const mode of ['iterator', 'null', 'undefined', 'string'])
    for (const failure of ['', 'reference', 'prefix', 'items', 'iterator', 'next', 'invoke', 'resume'])
      for (const replace of [false, true]) {
        const input = [name, mode, failure, replace];
        const expected = await observe(original, ...input);
        if (recovered) assert.deepEqual(await observe(recovered, ...input), expected, JSON.stringify(input));
        ++cases;
      }
console.log(JSON.stringify({cases, decompiled: !!recovered}));
