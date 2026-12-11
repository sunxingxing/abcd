// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for object literals with computed keys defined by
// DEFINEFIELDBYVALUE / DEFINEFIELDBYINDEX. Keys of every kind, including an
// object whose toString logs, compare key conversion count/order and results.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const symbol = Symbol('s');
const describe = o => Reflect.ownKeys(o).map(k => [typeof k === 'symbol' ? 'symbol' : k, o[k],
    Object.getOwnPropertyDescriptor(o, k).enumerable]);
let cases = 0;
const observe = async path => {
  const module = await load(path);
  const log = [];
  const keys = () => ['k', 3, 0, symbol, {toString() { log.push('toString'); return 'obj'; }},
                      {toString() { log.push('throw'); throw new Error('key'); }}];
  const results = [];
  for (const name of ['only', 'mixed', 'indexed', 'repeated'])
    for (const key of keys()) {
      try { results.push([name, describe(module[name](key, 'x'))]); }
      catch (error) { results.push([name, 'threw', error.message]); }
    }
  const failure = new Error('getter');
  const keyBox = (key, name = 'get') => ({get key() {
    log.push(name);
    if (key === failure) throw failure;
    return key;
  }});
  const save = {};
  const call = (name, inputs) => {
    try {
      const result = module[name](...inputs);
      results.push([name, result === failure ? 'caught getter' :
          result instanceof Error ? result.message : describe(result).map(([key, value, enumerable]) =>
            [key, value === save ? 'original value' : value, enumerable])]);
    } catch (error) { results.push([name, 'threw', error === failure, error.message]); }
  };
  for (const key of [...keys(), '__proto__', failure]) {
    call('readKey', [keyBox(key), save]);
    call('readKeys', [{a: keyBox(key, 'first getter'), b: keyBox(symbol, 'second getter')}, save]);
    call('selectedValue', [keyBox(key), true]);
    call('selectedValue', [keyBox(key), false]);
    call('caughtKey', [keyBox(key), save]);
    call('constantValue', [keyBox(key)]);
    const valueBox = {get value() {
      log.push('late value');
      if (key === failure) throw failure;
      return save;
    }};
    call('knownKey', [valueBox, true]);
    call('knownKey', [valueBox, false]);
    for (const name of ['sendKey', 'sendSpread', 'saveKey']) {
      const target = {get send() {
        log.push('callee');
        return function (first, object, second) {
          log.push(['invoked', this === target, first, object === second]);
          return object;
        };
      }};
      const box = Object.defineProperties(keyBox(key), {
        first: {get() {
          log.push('first argument');
          Object.defineProperty(target, 'send', {value: () => { throw new Error('new callee'); }});
          return 'first';
        }},
        rest: {get() {
          log.push('spread argument');
          if (key === failure) throw failure;
          return {get source() { log.push('spread getter'); return save; }};
        }},
      });
      call(name, [target, box, save]);
    }
  }
  return {results, log};
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original); cases = original.results.length;
console.log(JSON.stringify({cases}));
