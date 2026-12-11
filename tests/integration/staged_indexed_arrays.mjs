// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';

async function load(path) {
  return import('data:text/javascript;base64,' + (await readFile(path)).toString('base64'));
}

const original = await load(process.argv[2]);
const emitted = process.argv[3] ? await load(process.argv[3]) : null;

async function observe(module, method, state, fault, inherited = false) {
  let trace = '';
  let uses = 0;
  let writes = 0;
  let previous;
  const failure = Error(fault);
  function event(name, detail) {
    trace += `${name} ${JSON.stringify(detail)}\n`;
    if (name === fault) throw failure;
  }
  function describe(items) {
    const first = Object.getOwnPropertyDescriptor(items, '0');
    return [items.length, first?.writable, first?.enumerable, first?.configurable, items];
  }
  function receiver(name, items) {
    event(name, [this === input, previous === items, describe(items)]);
    previous = items;
  }
  const input = {
    get use() { event('lookup', this === input); return function(items) { receiver.call(this, 'use', items); }; },
    other(items) { receiver.call(this, 'other', items); },
    step() { event('step', this === input); return ++uses; },
    get append() { event('append'); return Boolean(state & 1); },
    get replace() { event('replace'); return Boolean(state & 2); },
    get count() { event('count'); return 2; },
    pick() {
      event('pick', this === input);
      if (!(state & 2)) return null;
      return function(callback) { event('picked', this === undefined); return callback(); };
    },
    error(error) { event('caught', error === failure); return 'caught'; },
    wait() {
      event('wait', this === input);
      return {then(resolve) { event('resume'); resolve(5); }};
    },
  };
  function element(name, present) {
    return present ? {get value() { event(name); return name; }} : null;
  }
  const first = element('first', state & 1);
  const second = element('second', state & 2);
  const third = element('third', state & 4);
  let result;
  let thrown;
  if (inherited) Object.defineProperty(Array.prototype, '0', {configurable: true, set() { ++writes; }});
  try {
    result = module[method](input, first, second, third);
    if (typeof result === 'function') result = result();
  } catch (error) {
    thrown = error === failure ? 'injected' : error.name;
  } finally {
    if (inherited) delete Array.prototype[0];
  }
  if (method === 'resumed') {
    const pending = result;
    result = undefined;
    try { result = await pending; }
    catch (error) { thrown = error === failure ? 'injected' : error.name; }
  }
  assert.equal(writes, 0, 'own-index initialization must bypass an inherited setter');
  return {trace, thrown, result, same: result === previous};
}

let cases = 0;
for (const method of ['observe', 'consumeOnce', 'mutate', 'values', 'repeat', 'capture', 'caught', 'resumed']) {
  for (const fault of ['', 'lookup', 'use', 'other', 'step', 'first', 'second', 'third', 'pick', 'picked', 'wait', 'resume']) {
    for (let state = 0; state < 8; ++state) {
      const args = [method, state, fault, method !== 'resumed' && state === 7];
      const expected = await observe(original, ...args);
      if (emitted) assert.deepEqual(await observe(emitted, ...args), expected, args.join(', '));
      ++cases;
    }
  }
}
console.log(JSON.stringify({cases, decompiled: Boolean(emitted)}));
