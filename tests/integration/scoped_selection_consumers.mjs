// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const emitted = process.argv[3] ? await load(process.argv[3]) : undefined;

function observe(module, operation, options, fail) {
  const trace = [];
  const fault = {};
  const touch = (...event) => {
    trace.push(event);
    if (trace.length === fail) throw fault;
  };
  const converted = token => ({
    [Symbol.toPrimitive](hint) { touch('coerce', token, hint); return 'coerce:' + token; },
  });
  function Formatter(value) {
    touch('construct', new.target === Formatter, value);
    const instance = this;
    instance.start = function () { touch('start', this === instance); return value + ':start'; };
    instance.stop = function () { touch('stop', this === instance); return value + ':stop'; };
  }
  Object.defineProperty(globalThis, 'Formatter', { configurable: true, get() {
    touch('formatter');
    return Formatter;
  }});
  const receiver = {
    get applyLabel() {
      touch('load callee');
      return function (value) { touch('invoke', this === receiver, value); };
    },
    [Symbol.toPrimitive](hint) { touch('coerce receiver', hint); return 'receiver'; },
  };
  let reads = 0;
  function entries(name) {
    return { get 7() {
      touch('index', name);
      const shape = options.values[reads++ % options.values.length];
      if (shape === 'missing') return undefined;
      if (shape === 'null') return null;
      return {
        get label() { touch('label', name); return shape === 'object' ? converted(name) : shape; },
        get time() { touch('time', name); return 11; },
        get end() { touch('end', name); return 26; },
      };
    }};
  }
  const input = {
    get enabled() { touch('enabled'); return options.enabled; },
    get ready() {
      touch('load ready');
      return function (index) {
        touch('ready', this === input, index);
        Object.defineProperty(receiver, 'applyLabel', { value() { touch('replacement'); } });
        return options.ready;
      };
    },
    get first() { touch('first'); return 'primary'; },
    get items() { touch('items'); return entries('items'); },
    get fallback() { touch('fallback'); return entries('fallback'); },
    get flag() { touch('flag'); return options.flag; },
    get seed() {
      touch('load seed');
      return function () { touch('seed', this === input); return converted('seed'); };
    },
  };
  try {
    const value = operation === 'run' ? module.run(receiver, input, 7) : module.make(receiver, input, 7)();
    return { trace, value };
  } catch (error) {
    if (error !== fault) throw error;
    return { trace, fault: true };
  } finally {
    delete globalThis.Formatter;
  }
}

let cases = 0;
for (const operation of ['run', 'make']) {
  for (const enabled of [false, true]) for (const ready of [false, true]) {
    for (const flag of [false, true]) for (const values of [
      [7], ['a', 'fallback'], ['missing', null], ['null', 4, 0], ['object', 'object', 'missing'],
    ]) {
      const options = { enabled, ready, flag, values };
      const expected = observe(original, operation, options, 0);
      assert.ok(expected.trace.some(event => event[0] === 'invoke'));
      assert.ok(!expected.trace.some(event => event[0] === 'replacement'));
      if (emitted) assert.deepEqual(observe(emitted, operation, options, 0), expected);
      ++cases;
      for (let fail = 1; fail <= expected.trace.length; ++fail) {
        const aborted = { trace: expected.trace.slice(0, fail), fault: true };
        assert.deepEqual(observe(original, operation, options, fail), aborted);
        if (emitted) assert.deepEqual(observe(emitted, operation, options, fail), aborted);
        ++cases;
      }
    }
  }
}
console.log(JSON.stringify({ cases, decompiled: Boolean(emitted) }));
