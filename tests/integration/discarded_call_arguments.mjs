// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';

async function load(path) {
  return import('data:text/javascript;base64,' + (await readFile(path)).toString('base64'));
}

const original = await load(process.argv[2]);
const emitted = process.argv[3] ? await load(process.argv[3]) : null;

async function observe(module, method, fault, replace, state) {
  const trace = [];
  const failure = Error('injected');
  function event(name, ...args) {
    trace.push([name, ...args]);
    if (name === fault) throw failure;
  }
  const out = {
    get take() {
      event('get method', this === out);
      return function(...args) { event('invoked', this === out, args); return args; };
    },
    get consume() {
      event('get consume', this === out);
      return function(args) { event('consume', this === out, args); return args; };
    },
    caught(error) { event('caught', this === out, error === failure); return 'caught'; },
  };
  function update(point) {
    if (replace !== point) return;
    Object.defineProperty(out, 'take', {
      configurable: true,
      value(...args) { event('replacement', this === out, args); return 'replacement'; },
    });
  }
  const property = {
    [Symbol.toPrimitive](hint) { event('key conversion', hint, this === property); return 'take'; },
  };
  const data = {
    valueOf() { event('discarded coercion'); return 7; },
  };
  const input = {
    get first() { event('first', this === input); update('first'); return state ? data : undefined; },
    get second() { event('second', this === input); update('second'); return state ? data : null; },
    notify() { event('notify', this === input); update('notify'); return state; },
    final() { event('final', this === input); return 3; },
    value() { event('value', this === input); return state ? 4 : null; },
    key() { event('key', this === input); return state ? property : 'take'; },
    wait() {
      event('wait', this === input);
      return {then(resolve) { event('resume'); update('resume'); resolve(state ? data : undefined); }};
    },
  };
  const codes = {
    get KEY() { event('code', this === codes); update('code'); return state ? 'code' : 0; },
  };
  try {
    return {trace, result: await module[method](out, input, codes)};
  } catch (error) {
    return {trace, thrown: error === failure ? 'injected' : error.name};
  }
}

let cases = 0;
for (const method of ['several', 'caught', 'repeated', 'captured'])
  for (const fault of ['', 'get method', 'get consume', 'consume', 'first', 'second', 'notify',
    'final', 'value', 'key', 'key conversion', 'code', 'wait', 'resume', 'invoked', 'replacement'])
    for (const replace of ['', 'first', 'second', 'notify', 'resume', 'code'])
      for (const state of [false, true]) {
        const args = [method, fault, replace, state];
        const expectation = await observe(original, ...args);
        if (emitted) assert.deepEqual(await observe(emitted, ...args), expectation, args.join(', '));
        cases++;
      }
console.log(JSON.stringify({cases, decompiled: Boolean(emitted)}));
