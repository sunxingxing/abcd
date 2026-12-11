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
  function event(...items) {
    trace.push(items);
    if (items[0] === fault) throw failure;
  }
  const item = {
    get name() { event('name', this === item); return 'chosen'; },
    [Symbol.toPrimitive](hint) { event('convert', hint, this === item); return 17; },
  };
  const value = state === 'object' ? item : state === 'zero' ? 0 :
    state === 'null' ? null : undefined;
  const values = {
    hint: {toString() { event('hint', this === values.hint); return 'hint'; }},
    label: value,
    score: value,
    suffix: value,
  };
  function assign(base, fields) {
    event('assign', this === sink, base, fields);
    return fields;
  }
  const sink = {
    get assign() {
      event('get assign');
      return assign;
    },
    base() {
      event('base', this === sink);
      if (replace === 'base') update();
      return 2;
    },
    fail(error) {
      event('catch', this === sink, error === failure, error.name);
      return 'caught';
    },
  };
  function update() {
    Object.defineProperty(sink, 'assign', {
      configurable: true,
      value() { event('replacement'); return 'replacement'; },
    });
  }
  const nav = {
    get(key) { event('get ' + key, this === nav); return values[key]; },
  };
  const fallback = {
    get id() { event('fallback id', this === fallback); return state === 'empty' ? null : item; },
    get name() { event('fallback name', this === fallback); return 'fallback'; },
  };
  const model = {
    get id() { event('id'); return 'id'; },
    get nav() {
      event('get nav');
      if (replace === 'nav') update();
      return state === 'missing' || state === 'empty' ? null : nav;
    },
    get fallback() { event('fallback'); return state === 'empty' ? undefined : fallback; },
    get defaultItem() { event('default'); return item; },
  };
  try {
    const result = await module[method](sink, model, 3);
    return {trace, result};
  } catch (error) {
    return {trace, thrown: error === failure ? 'injected' : error.name};
  }
}

let cases = 0;
for (const method of ['text', 'property', 'number'])
  for (const state of ['object', 'zero', 'null', 'undefined', 'missing', 'empty'])
    for (const fault of ['', 'get assign', 'base', 'id', 'get nav', 'hint', 'get label',
      'get suffix', 'get score', 'fallback', 'fallback id', 'fallback name',
      'default', 'name', 'convert', 'assign'])
      for (const replace of ['', 'base', 'nav']) {
        const args = [method, state, fault, replace];
        const expected = await observe(original, ...args);
        if (emitted) assert.deepEqual(await observe(emitted, ...args), expected, args.join(', '));
        cases++;
      }
console.log(JSON.stringify({cases, decompiled: Boolean(emitted)}));
