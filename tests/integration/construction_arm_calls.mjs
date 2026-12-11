// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const [original, emitted] = process.argv.slice(2);
let generation = 0;
async function run(path) {
  const source = readFileSync(path, 'utf8') + '\n//' + generation++;
  const mod = await import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'));
  const results = [];
  for (const name of Object.keys(mod).sort())
  for (const condition of [false, true, 0, 1, null, {}, {p: true}, {p: false}])
  for (const y of [undefined, null, false, 0, -0, '', 7, NaN, {token: 'y'}, {p: 'nested'}, {p: {token: 'nested'}}])
  for (const z of [undefined, null, false, 0, -0, '', 7, NaN, {token: 'z'}])
  for (const mode of ['none', 'x', 'callee1', 'callee2', 'y', 'z', 'invoke1', 'invoke2',
      'replace', 'noncallable', 'null-object', 'null-argument']) {
    const log = [];
    const o = {};
    let reads = 0, calls = 0;
    const method = version => ({configurable: true, get() {
      ++reads; log.push(['callee', reads, version]);
      if (mode === 'callee'+reads) throw new Error(mode);
      if (mode === 'noncallable') return 1;
      return function(value) {
        ++calls; log.push(['invoke', calls, version, this === o, value]);
        if (mode === 'invoke'+calls) throw new Error(mode);
        return value;
      };
    }});
    Object.defineProperty(o, 'm', method(0));
    const a = {};
    for (const [key, value] of [['x', condition], ['y', y], ['z', z]]) Object.defineProperty(a, key, {get() {
      log.push(key);
      if (mode === key) throw new Error(mode);
      if (mode === 'replace') Object.defineProperty(o, 'm', method(key));
      return value;
    }});
    try {
      const result = mod[name](mode === 'null-object' ? null : o,
          mode === 'null-argument' ? null : a, condition);
      const identities = [[0], ['bottom'], ['right'], ['width', 'bottom'], ['width', 'right'], ['first', 'bottom']].map(path => {
        let value = result;
        for (const key of path) value = value?.[key];
        return [value === y, value === z];
      });
      results.push({log, result, identities,
        descriptors: result === undefined ? [] : Object.entries(Object.getOwnPropertyDescriptors(result))});
    } catch (error) {
      results.push({log, error: error instanceof TypeError ? [error.name] : [error.name, error.message]});
    }
  }
  // Nested getters are non-enumerable so assertions do not execute them.
  // Compare the selected identities separately from their structural values.
  for (const name of Object.keys(mod).sort())
  for (const condition of [false, true])
  for (const choice of ['object', 'null', 'false'])
  for (const mode of ['none', 'p', 'y', 'z', 'callee', 'invoke', 'replace', 'noncallable',
      'null-object', 'null-argument']) {
    const log = [], selectedY = {token: 'selected-y'}, selectedZ = {token: 'selected-z'};
    const o = {};
    const method = version => ({configurable: true, get() {
      log.push(['callee', version]);
      if (mode === 'callee') throw new Error(mode);
      if (mode === 'noncallable') return 1;
      return function(value) {
        log.push(['invoke', version, this === o, value]);
        if (mode === 'invoke') throw new Error(mode);
        return value;
      };
    }});
    Object.defineProperty(o, 'm', method(0));
    const carrier = (key, value) => {
      const object = {token: key};
      Object.defineProperty(object, 'p', {get() {
        log.push(['p', key]);
        if (mode === 'p') throw new Error(mode);
        if (mode === 'replace') Object.defineProperty(o, 'm', method('p'));
        return value;
      }});
      return object;
    };
    const y = choice === 'object' ? carrier('y', selectedY) : choice === 'null' ? null : false;
    const z = carrier('z', selectedZ), a = {};
    for (const [key, value] of [['x', condition], ['y', y], ['z', z]]) Object.defineProperty(a, key, {get() {
      log.push(key);
      if (mode === key) throw new Error(mode);
      if (mode === 'replace') Object.defineProperty(o, 'm', method(key));
      return value;
    }});
    try {
      const result = mod[name](mode === 'null-object' ? null : o, mode === 'null-argument' ? null : a, condition);
      const identities = [[0], ['bottom'], ['right'], ['width', 'bottom'], ['first', 'bottom']].map(path => {
        let value = result;
        for (const key of path) value = value?.[key];
        return [value === y, value === z, value === selectedY, value === selectedZ];
      });
      results.push({log, result, identities});
    } catch (error) {
      results.push({log, error: error instanceof TypeError ? [error.name] : [error.name, error.message]});
    }
  }
  return results;
}
const expected = await run(original), actual = await run(emitted);
assert.equal(actual.length, expected.length);
for (let i = 0; i < expected.length; ++i) assert.deepEqual(actual[i], expected[i], `case ${i}`);
console.log(JSON.stringify({cases: expected.length, passed: true}));
