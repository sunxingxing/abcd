// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

const load = file => import('data:text/javascript;base64,' + readFileSync(file).toString('base64'));
const original = await load(process.argv[2]);
const emitted = process.argv[3] ? await load(process.argv[3]) : undefined;

function observe(module, operation, options, abort) {
  const trace = [];
  const fault = {};
  const touch = (...event) => {
    trace.push(event);
    if (trace.length === abort) throw fault;
  };
  const target = { get present() {
    touch('read callee');
    return function (value) {
      touch('present', this === target, value);
      return value;
    };
  }};
  const modes = options.modes.values();
  const input = {
    get enabled() { touch('enabled'); return options.enabled; },
    get mode() { touch('mode'); return modes.next().value; },
    get now() { touch('now'); return options.now; },
    get date() { touch('date'); return 9; },
    get suffix() { touch('suffix'); return '!'; },
    get info() {
      touch('info');
      if (options.info === 'none') return null;
      return { get date() {
        touch('info date');
        if (options.info === 'no date') return undefined;
        return { get code() { touch('code'); return options.info; } };
      }};
    },
  };
  function format(date, settings) {
    const kind = typeof settings === 'object' ? settings.kind : settings;
    if (typeof settings === 'object') assert.deepEqual(settings.data, []);
    touch('format', date, kind);
    if (kind === 1) {
      Object.defineProperty(target, 'present', {value() { touch('replacement'); }});
    }
    return { [Symbol.toPrimitive](hint) {
      touch('coerce', kind, hint);
      return String(kind);
    }};
  }
  try {
    const result = module[operation](target, input, format);
    return { trace, value: operation === 'captured' ? result() : result };
  } catch (error) {
    if (error !== fault) throw error;
    return { trace, fault: true };
  }
}

let cases = 0;
for (const operation of ['direct', 'captured']) for (const enabled of [false, true]) {
  for (const modes of [[1], [0, 2], [0, 0]]) for (const now of [undefined, 4]) {
    for (const info of ['none', 'no date', 4, 15]) {
      const options = { enabled, modes, now, info };
      const expected = observe(original, operation, options, 0);
      const has = name => expected.trace.some(event => event[0] === name);
      assert.equal(has('format'), enabled);
      assert.equal(has('coerce'), enabled);
      assert.ok(!has('replacement'));
      if (enabled) {
        const event = name => expected.trace.findIndex(row => row[0] === name);
        assert.ok(event('enabled') < event('format') && event('coerce') < event('mode'));
      }
      if (emitted) assert.deepEqual(observe(emitted, operation, options, 0), expected);
      ++cases;
      for (let abort = 1; abort <= expected.trace.length; ++abort) {
        const short = { trace: expected.trace.slice(0, abort), fault: true };
        assert.deepEqual(observe(original, operation, options, abort), short);
        if (emitted) assert.deepEqual(observe(emitted, operation, options, abort), short);
        ++cases;
      }
    }
  }
}
console.log(JSON.stringify({ cases, decompiled: Boolean(emitted) }));
