// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

// Arrays have a private construction interval, but their iterator and later
// method lookup are observable. Observe reference identity, lookup/call order,
// coercion and abrupt completion independently of the decompiler's plans.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' + Buffer.from(
  `${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const originalJoin = Object.getOwnPropertyDescriptor(Array.prototype, 'join');
const names = ['format', 'later', 'guarded', 'direct', 'nested', 'copied', 'shared',
  'stored', 'storedLater', 'storedGuarded'];
const failures = ['none', 'iterator', 'next', 'value', 'coercion', 'joinGetter', 'joinCall',
  'outerGetter', 'outerCall', 'targetGetter', 'storeSetter'];

async function observe(path) {
  const mod = await load(path);
  const results = [];
  for (const name of names) for (const count of [0, 2]) for (const failure of failures) {
    const log = [];
    let marked;
    const x = {toString() {
      log.push('coerce x');
      if (failure === 'coercion') throw new SyntaxError('coercion');
      return 'x';
    }};
    const o = {mark(items) { log.push(['mark', this === o, items[0] === x]); marked = items; }};
    const target = version => ({set value(items) {
      log.push(['store', version, items[0] === x, items.length]);
      if (failure === 'storeSetter') throw new URIError('setter');
    }});
    let destination = target('original');
    Object.defineProperty(o, 'target', {get() {
      log.push('get target');
      if (failure === 'targetGetter') throw new URIError('target');
      return destination;
    }});
    const method = version => ({configurable: true, get() {
      log.push(['get m', version]);
      if (failure === 'outerGetter') throw new TypeError('getter');
      return function(a, b, value) {
        log.push(['call m', version, this === o, a, b,
          Array.isArray(value) ? ['array', value[0] === x, value.length] : value]);
        if (failure === 'outerCall') throw new TypeError('call');
        return 'result';
      };
    }});
    Object.defineProperty(o, 'm', method('original'));
    const args = {get [Symbol.iterator]() {
      log.push('get iterator');
      if (failure === 'iterator') throw new RangeError('iterator');
      return function() {
        log.push(['iterator', this === args]);
        Object.defineProperty(o, 'm', method('replacement'));
        destination = target('replacement');
        let index = 0;
        return {next() {
          log.push(['next', index]);
          if (failure === 'next') throw new RangeError('next');
          const value = index++;
          return {done: value >= count, get value() {
            log.push(['value', value]);
            if (failure === 'value') throw new RangeError('value');
            return value;
          }};
        }, return() { log.push('iterator return'); return {done: true}; }};
      };
    }};
    Object.defineProperty(Array.prototype, 'join', {configurable: true, get() {
      log.push(['get join', Array.isArray(this), marked ? this === marked : null]);
      if (failure === 'joinGetter') throw new EvalError('join getter');
      return function(separator) {
        log.push(['join', Array.isArray(this), this[0] === x, marked ? this === marked : null]);
        if (failure === 'joinCall') throw new EvalError('join call');
        return Reflect.apply(originalJoin.value, this, [separator]);
      };
    }});
    let result;
    try { result = ['value', await mod[name](o, 'a', 'b', x, args)]; }
    catch (e) { result = ['throw', e.constructor.name]; }
    finally { Object.defineProperty(Array.prototype, 'join', originalJoin); }
    results.push([name, count, failure, result, log]);
  }
  return results;
}

const original = await observe(originalPath);
const emitted = await observe(emittedPath);
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: original.length}));
