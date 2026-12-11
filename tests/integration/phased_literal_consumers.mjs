// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

// Observe construction, branch selection, reference identity and abrupt
// completion independently of the engine's original-phi ownership proof.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' + Buffer.from(
  `${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const bases = ['direct', 'following', 'plain', 'returned', 'assigned', 'shared'];
const modes = ['none', 'callee', 'x', 'y', 'target', 'setter', 'call', 'mark',
  'caught', 'replace', 'noncallable', 'inherited'];

async function observe(path) {
  const mod = await load(path);
  const results = [];
  for (const base of bases) for (const suffix of ['', 'Async'])
  for (const flag of [false, true]) for (const mode of modes) {
    const name = base + suffix;
    const log = [];
    let marked;
    const describe = value => {
      if (value === undefined) return ['undefined'];
      if (value === null || typeof value !== 'object') return value;
      return Object.keys(value).map(key => {
        const d = Object.getOwnPropertyDescriptor(value, key);
        const v = typeof d.value === 'function' ? ['callback', d.value()] : d.value;
        return [key, v, d.writable, d.enumerable, d.configurable];
      });
    };
    const o = function(value) {
      log.push(['plain', this === undefined, describe(value)]);
      if (mode === 'call') throw new TypeError('call');
      return 'result';
    };
    o.mark = function(value) {
      log.push(['mark', this === o]);
      marked = value;
      if (mode === 'mark') throw new EvalError('mark');
    };
    const method = version => ({configurable: true, get() {
      log.push(['callee', version]);
      if (mode === 'callee') throw new TypeError('callee');
      if (mode === 'noncallable') return 42;
      return function(...values) {
        log.push(['call', version, this === o, marked ? values[0] === marked : null,
          values.map(describe)]);
        if (mode === 'call') throw new TypeError('call');
        return 'result';
      };
    }});
    Object.defineProperty(o, 'm', method('original'));
    const target = version => ({set value(value) {
      log.push(['store', version, describe(value)]);
      if (mode === 'setter') throw new URIError('setter');
    }});
    let destination = target('original');
    Object.defineProperty(o, 'target', {get() {
      log.push('target');
      if (mode === 'target') throw new URIError('target');
      return destination;
    }});
    const input = {caught(e) {
      log.push(['caught', this === input, e.constructor.name]);
      if (mode === 'caught') throw new SyntaxError('caught');
      return 'caught';
    }};
    for (const key of ['x', 'y']) Object.defineProperty(input, key, {get() {
      log.push(key);
      if (mode === key || mode === 'caught') throw new RangeError(key);
      if (mode === 'replace') {
        Object.defineProperty(o, 'm', method('replacement'));
        destination = target('replacement');
      }
      return key + '-value';
    }});
    if (mode === 'inherited') for (const key of ['x', 'y', 'v'])
      Object.defineProperty(Object.prototype, key, {configurable: true, set() {
        log.push(['inherited setter', key]);
        throw new Error('inherited');
      }});
    let result;
    try { result = ['value', describe(await mod[name](o, flag, input))]; }
    catch (e) { result = ['throw', e.constructor.name]; }
    finally {
      if (mode === 'inherited') for (const key of ['x', 'y', 'v'])
        delete Object.prototype[key];
    }
    results.push([name, flag, mode, result, log]);
  }
  return results;
}

const original = await observe(originalPath);
const emitted = await observe(emittedPath);
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: original.length}));
