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
  const failure = Error('injected');
  function event(name, ...values) {
    trace.push([name, ...values]);
    if (fault === name) throw failure;
  }
  const comparable = {
    [Symbol.toPrimitive](hint) { event('coerce', hint, this === comparable); return 1; },
  };
  const status = method === 'caught' ? {
    then(resolve) { event('resume'); resolve(comparable); },
  } : comparable;
  const out = {
    get take() {
      event('get take', this === out);
      return function(value) { event('take', this === out, value); return value; };
    },
    caught(error) { event('caught', this === out, error === failure); return 'caught'; },
  };
  function update() {
    Object.defineProperty(out, 'take', {
      configurable: true,
      value(value) { event('replacement', this === out, value); return 'replacement'; },
    });
  }
  const first = {
    get detail() { event('first detail', this === first); return firstValue; },
    read() { event('first method', this === first); return firstValue; },
  };
  const second = {
    get detail() { event('second detail', this === second); return secondValue; },
    read() { event('second method', this === second); return secondValue; },
  };
  const firstValue = {
    get status() { event('first status', this === firstValue); return state === 'self' ? 0 : '0'; },
  };
  const secondValue = {
    get status() {
      event('second status', this === secondValue);
      if (replace === 'second status') update();
      return state === 'fallback' || state === 'last' ? 2 : status;
    },
  };
  const input = {
    get first() {
      event('first input', this === input);
      if (replace === 'first input') update();
      return state === 'no first' ? undefined : first;
    },
    get second() { event('second input', this === input); return state === 'no second' ? null : second; },
    get third() {
      event('third input', this === input);
      return state === 'last' ? {detail: {get status() { event('third status'); return 5; }}} : null;
    },
  };
  const flags = {
    get SELF() { event('self', this === flags); return 'self'; },
    get ALL() { event('all', this === flags); return 'all'; },
    get LAST() { event('last', this === flags); return 'last'; },
  };
  try {
    return {trace, result: await module[method](out, input, flags)};
  } catch (error) {
    return {trace, thrown: error === failure ? 'injected' : error.name};
  }
}

let cases = 0;
for (const method of ['choose', 'caught', 'repeated', 'captured'])
  for (const state of ['self', 'all', 'fallback', 'last', 'no first', 'no second'])
    for (const fault of ['', 'get take', 'first input', 'first detail', 'first method',
      'first status', 'second input', 'second detail', 'second method', 'second status',
      'third input', 'third status', 'self', 'all', 'last', 'take', 'coerce', 'resume'])
      for (const replace of ['', 'first input', 'second status']) {
        const args = [method, state, fault, replace];
        const expected = await observe(original, ...args);
        if (emitted) assert.deepEqual(await observe(emitted, ...args), expected, args.join(', '));
        cases++;
      }
console.log(JSON.stringify({cases, decompiled: Boolean(emitted)}));
