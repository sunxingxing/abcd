// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const [source, emitted] = process.argv.slice(2);
let serial = 0;
async function observe(text) {
  const {build, scalar} = await import('data:text/javascript;base64,' + Buffer.from(text + `\n// ${serial++}`).toString('base64'));
  const out = [];
  for (const mode of ['plain', 'promise', 'thenable', 'reject-a', 'reject-b', 'throw-a', 'throw-b',
    'getter-a', 'getter-b', 'resolve-throw', 'reject-resolve']) {
    const log = [], payloads = {a: {id: 'a'}, b: {id: 'b'}};
    const read = key => {
      log.push('read-' + key);
      if (mode === 'throw-' + key) throw new Error(mode);
      if (mode === 'plain') return payloads[key];
      if (mode === 'promise') return Promise.resolve(payloads[key]);
      return {
        get then() {
          log.push('get-then-' + key);
          if (mode === 'getter-' + key) throw new Error(mode);
          return (resolve, reject) => {
            log.push('then-' + key);
            if (mode === 'reject-' + key || mode === 'reject-resolve') reject(new Error(mode));
            resolve(payloads[key]);
            if (mode === 'resolve-throw') throw new Error(mode);
          };
        }
      };
    };
    const pending = build(read, log);
    log.push('returned');
    queueMicrotask(() => log.push('tick'));
    let value;
    try {
      const result = await pending;
      value = typeof result === 'string' ? result : result.map(item => [item.key,
        item.value === payloads[item.key], Object.getOwnPropertyDescriptor(item, 'value').writable]);
    } catch (error) { value = ['rejected', error.message]; }
    out.push([mode, value, log]);
  }
  // Own literal definitions must not invoke inherited setters after resume.
  let setters = 0;
  Object.defineProperty(Object.prototype, 'value', {configurable: true, set() { ++setters; }});
  try {
    const result = await build(key => Promise.resolve(key), []);
    out.push([result.map(item => item.value), setters]);
  } finally { delete Object.prototype.value; }
  out.push(await scalar(value => Promise.resolve(value)));
  try { await scalar(() => {
    const rejected = Promise.reject(new Error('scalar-rejection'));
    rejected.catch(() => {}); // The no-await oracle mutant must not leak an unhandled rejection.
    return rejected;
  }); }
  catch (error) { out.push(error.message); }
  return out;
}
const original = readFileSync(source, 'utf8');
const expected = await observe(original);
if (emitted) assert.deepEqual(await observe(readFileSync(emitted, 'utf8')), expected);
const mutants = [original.replaceAll('await read', 'read'), original.replace("read('a')", "read('b')")];
for (const mutant of mutants) {
  let actual;
  try { actual = await observe(mutant); } catch (error) { actual = error.name; }
  assert.notDeepEqual(actual, expected);
}
console.log(JSON.stringify({cases: expected.length, mutants: mutants.length, decompiled: !!emitted}));
