// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';

async function load(path) {
  return import('data:text/javascript;base64,' + (await readFile(path)).toString('base64'));
}

const original = await load(process.argv[2]);
const emitted = process.argv[3] ? await load(process.argv[3]) : null;

async function observe(module, method, state, fault, replace) {
  const trace = [];
  const injected = Error(fault);
  const first = state & 1 ? 'first' : 0;
  const second = state & 2 ? 'second' : null;
  function event(name, ...args) {
    trace.push([name, ...args]);
    if (name === fault) throw injected;
    if (name === replace) {
      Object.defineProperty(out, 'take', {configurable: true,
        value(...values) { event('replacement', this === out, values.map(normalize)); return 'replacement'; }});
    }
  }
  const out = {
    get take() {
      event('lookup', this === out);
      return function(...args) { event('call', this === out, args.map(normalize)); return args.map(normalize); };
    },
  };
  const key = {[Symbol.toPrimitive](hint) { event('key conversion', this === key, hint); return 'take'; }};
  const value = {get selected() { event('spread field', this === value); return 7; }};
  // Preserve identity in observations without triggering this getter just
  // because the oracle logs an argument. Object spread actually reads it.
  function normalize(item) {
    if (item === value) return 'value';
    if (Array.isArray(item)) return item.map(normalize);
    if (item && typeof item === 'object')
      return Object.fromEntries(Object.entries(item).map(([key, element]) => [key, normalize(element)]));
    return item;
  }
  const input = {
    out, first, second,
    get value() { event('value', this === input); return value; },
    get detail() { event('detail', this === input); return 2; },
    left() { event('left', this === input); return 3; },
    right() { event('right', this === input); return 4; },
    tail() { event('tail', this === input); return 5; },
    key() { event('key', this === input); return key; },
    get count() { event('count'); return 2; },
    wait() {
      event('wait', this === input);
      return {then(resolve) { event('resume'); resolve(value); }};
    },
    values() {
      event('values', this === input);
      return {
        [Symbol.iterator]() {
          event('iterator');
          let index = 0;
          return {next() { event('next', index); return {done: index === 2, value: index++}; }};
        },
      };
    },
    observe(fn) {
      event('observe', this === input);
      try { return fn(input); }
      catch (error) { event('early', error.name); }
    },
    error(error) { event('caught', this === input, error === injected, error.name); return 'caught'; },
  };
  try {
    const result = method === 'captured' ? module.captured(input)(input) : await module[method](out, input, first, second);
    return {trace, result};
  } catch (error) {
    return {trace, thrown: error === injected ? 'injected' : error.name};
  }
}

let cases = 0;
for (const method of ['guarded', 'nested', 'several', 'expanded', 'copied', 'computed', 'repeated', 'suspended', 'captured'])
  for (let state = 0; state < 4; ++state)
    for (const fault of ['', 'lookup', 'value', 'detail', 'left', 'right', 'tail', 'key', 'key conversion',
      'spread field', 'values', 'iterator', 'next', 'wait', 'resume', 'observe', 'call'])
      for (const replace of ['', 'value', 'next', 'resume']) {
        const args = [method, state, fault, replace];
        const expected = await observe(original, ...args);
        if (emitted) assert.deepEqual(await observe(emitted, ...args), expected, args.join(', '));
        ++cases;
      }
console.log(JSON.stringify({cases, decompiled: Boolean(emitted)}));
