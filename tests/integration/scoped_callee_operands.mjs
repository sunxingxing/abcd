// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

const load = file => import('data:text/javascript;base64,' + readFileSync(file).toString('base64'));
const original = await load(process.argv[2]);
const emitted = process.argv[3] ? await load(process.argv[3]) : undefined;

function observe(module, name, options, abort) {
  const trace = [];
  const fault = {};
  const touch = (...event) => {
    trace.push(event);
    if (trace.length === abort) throw fault;
  };
  let converted;
  const sink = { get create() {
    touch('read create');
    return function (value) {
      touch('create', this === sink, typeof value === 'object' ? value === converted : value);
      return value;
    };
  }};
  const values = [options.enabled ? 12 : 0, -4].values();
  const data = { get temp() { const value = values.next().value; touch('temp', value); return value; } };
  const state = {
    get data() { touch('read data'); return data; },
    get unit() { touch('read unit'); return 7; },
  };
  function convert(value) {
    touch('convert', this === undefined, value);
    converted = { [Symbol.toPrimitive](hint) { touch('suffix coercion', hint); return value; } };
    return converted;
  }
  const replacement = () => { touch('unexpected replacement'); return 'incorrect'; };
  const api = { get format() {
    touch('read format');
    return function (value, unit) {
      touch('format', this === api, value, unit);
      Object.defineProperty(globalThis, 'convertTemperature', {value: replacement, configurable: true});
      return options.format;
    };
  }};
  if (!options.missing) Object.defineProperty(globalThis, 'convertTemperature', { configurable: true, get() {
    touch('read convert');
    return convert;
  }});
  try {
    const value = name === 'captured' ? module.captured(sink, api, state, convert)(options.enabled)
      : module.direct(sink, api, options.noData ? null : data, 7);
    if (name === 'captured' && options.enabled) assert.equal(value, converted);
    return { trace, value: name === 'captured' && options.enabled ? 'object' : value };
  } catch (error) {
    if (error === fault) return { trace, fault: true };
    if (error instanceof ReferenceError) return {trace, referenceError: true};
    throw error;
  } finally {
    delete globalThis.convertTemperature;
  }
}

let cases = 0;
for (const name of ['direct', 'captured']) for (const enabled of [false, true]) {
  for (const format of [undefined, null, '0', '19']) for (const noData of [false, true]) {
    for (const missing of [false, true]) {
      const options = {enabled, format, noData, missing};
      const expected = observe(original, name, options, 0);
      const entered = enabled && (name === 'captured' || !noData);
      const available = name === 'captured' || !missing;
      assert.equal(Boolean(expected.referenceError), entered && !available);
      const names = expected.trace.map(event => event[0]);
      assert.equal(names.includes('format'), entered && available);
      assert.ok(!names.includes('unexpected replacement'));
      if (name === 'direct' && entered && available)
        assert.ok(names.indexOf('read convert') < names.indexOf('read format'));
      if (emitted) assert.deepEqual(observe(emitted, name, options, 0), expected);
      ++cases;
      for (let i = 1; i <= expected.trace.length; ++i) {
        const short = { trace: expected.trace.slice(0, i), fault: true };
        if (emitted) assert.deepEqual(observe(emitted, name, options, i), short);
        assert.deepEqual(observe(original, name, options, i), short);
        ++cases;
      }
    }
  }
}
console.log(JSON.stringify({cases, decompiled:Boolean(emitted)}));
