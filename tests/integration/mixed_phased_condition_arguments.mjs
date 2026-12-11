// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

// A short-circuit predicate is an execution tree, not an eager list of
// Boolean inputs. Observe skipped getters, retained values and callee timing.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' + Buffer.from(
  `${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const names = ['either', 'both', 'callback', 'asyncEither', 'asyncBoth', 'asyncCallback', 'calls', 'asyncCalls', 'statement', 'statementValue'];
const modes = ['none', 'x', 'y', 'z', 'arm', 'callee', 'invoke', 'replace', 'noncallable', 'f', 'g', 'null-base'];

async function observe(path) {
  const mod = await load(path);
  const results = [];
  const truthy = {tag: 'truthy', [Symbol.toPrimitive]() { throw new Error('coercion'); }};
  const inputs = Array.from({length: 8}, (_, bits) =>
    [Boolean(bits & 1), Boolean(bits & 2), Boolean(bits & 4)]);
  inputs.push([undefined, 1, 0], [null, '', truthy], [truthy, null, undefined], [0, truthy, 'z']);
  for (const name of names) for (let index = 0; index < inputs.length; ++index)
  for (const mode of modes) {
    const log = [];
    const values = inputs[index];
    const a = {};
    const describe = value => {
      if (value === undefined) return ['undefined'];
      if (value === truthy) return ['identity', 'truthy'];
      if (typeof value === 'function') return ['callback', value()];
      if (value === null || typeof value !== 'object') return value;
      return Object.keys(value).map(key => [key, describe(value[key])]);
    };
    const o = {};
    const method = version => ({configurable: true, get() {
      log.push(['callee', version]);
      if (mode === 'callee') throw new TypeError('callee');
      if (mode === 'noncallable') return 42;
      return function(...args) {
        log.push(['invoke', version, this === o, args.map(describe)]);
        if (mode === 'invoke') throw new EvalError('invoke');
        return 'result';
      };
    }});
    Object.defineProperty(o, 'm', method('original'));
    const read = key => {
      log.push(key);
      if (mode === key) throw new RangeError(key);
      if (mode === 'replace') Object.defineProperty(o, 'm', method('replacement'));
    };
    for (const [i, key] of ['left', 'right'].entries())
      Object.defineProperty(o, key, {get() { read(key); return values[i]; }});
    for (const [i, key] of ['x', 'y', 'z'].entries())
      Object.defineProperty(a, key, {get() { read(key); return values[i]; }});
    for (const key of ['arm', 'other', 'after'])
      Object.defineProperty(a, key, {get() { read(key); return key + '-value'; }});
    for (const [i, key] of ['f', 'g'].entries())
      Object.defineProperty(a, key, {get() {
        log.push(['get', key]);
        return function() {
          log.push(['receiver', key, this === a]);
          read(key);
          return values[i + 1];
        };
      }});
    let result;
    try { result = ['value', await mod[name](o, mode === 'null-base' ? null : a)]; }
    catch (e) { result = ['throw', e.constructor.name]; }
    results.push([name, index, mode, result, log]);
  }
  return results;
}

const original = await observe(originalPath);
const emitted = await observe(emittedPath);
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: original.length}));
