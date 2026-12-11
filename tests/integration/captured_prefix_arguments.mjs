// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const [source, emitted] = process.argv.slice(2);
const load = path => import('data:text/javascript;base64,' + Buffer.from(readFileSync(path, 'utf8')).toString('base64'));
const show = value => typeof value === 'bigint' ? `${value}n` : typeof value === 'symbol' ? 'symbol' :
  typeof value === 'object' && value !== null ? 'object' : typeof value === 'number' && Number.isNaN(value) ? 'NaN' : value;
// Independent model for the explicitly enumerated primitives and valueOf
// objects below. Resolve the callee/receiver, read the cell, convert once,
// compute, commit the cell, compose the argument, then invoke the saved callee.
const model = (delta, mutant = '') => (target, initial) => {
  let value = initial;
  return [() => {
    let raw;
    if (mutant === 'earlyRead') raw = value;
    const callee = target.send;
    if (mutant !== 'earlyRead') raw = value;
    const primitive = raw !== null && typeof raw === 'object' ? raw.valueOf() : raw;
    const numeric = typeof primitive === 'bigint' ? primitive : +primitive;
    const next = numeric + (typeof numeric === 'bigint' ? BigInt(delta) : delta);
    if (mutant !== 'lateStore') value = next;
    const argument = 'count:' + (mutant === 'postfix' ? numeric : next) + ';';
    const result = Reflect.apply(callee, mutant === 'lostReceiver' ? undefined : target, [argument]);
    if (mutant === 'lateStore') value = next;
    return result;
  }, () => value, next => { value = next; }];
};
const observe = factory => {
  const cases = [];
  for (const mode of ['normal', 'getterReset', 'getterThrow', 'conversionReset', 'conversionThrow', 'callThrow']) {
    for (const kind of ['number', 'string', 'bigint', 'undefined', 'null', 'nan', 'symbol', 'object', 'bigObject']) {
      const trace = []; let api;
      const initial = kind === 'object' || kind === 'bigObject' ? {valueOf() {
        trace.push('convert');
        if (mode === 'conversionReset') api[2](40);
        if (mode === 'conversionThrow') throw new RangeError('conversion');
        return kind === 'bigObject' ? 5n : 5;
      }} : ({number: 1, string: '3', bigint: 2n, undefined, null: null, nan: NaN, symbol: Symbol('v')})[kind];
      const target = {get send() {
        trace.push('get');
        if (mode === 'getterReset') api[2](8n);
        if (mode === 'getterThrow') throw new RangeError('getter');
        return function(argument) {
          trace.push(['call', this === target, argument, show(api[1]())]);
          if (mode === 'callThrow') throw new RangeError('call');
          return 'ok';
        };
      }};
      api = factory(target, initial);
      let result;
      try { result = ['return', api[0]()]; }
      catch (error) { result = ['throw', error.constructor.name]; }
      cases.push([mode, kind, trace, result, show(api[1]())]);
    }
  }
  return cases;
};
const original = await load(source);
const recovered = emitted ? await load(emitted) : null;
let cases = 0, mutations = 0;
for (const [name, delta] of [['increment', 1], ['decrement', -1]]) {
  const expected = observe(model(delta));
  assert.deepEqual(observe(original[name]), expected);
  if (recovered) assert.deepEqual(observe(recovered[name]), expected);
  for (const mutant of ['earlyRead', 'lateStore', 'postfix', 'lostReceiver']) {
    assert.notDeepEqual(observe(model(delta, mutant)), expected, mutant);
    ++mutations;
  }
  cases += expected.length;
}
console.log(JSON.stringify({cases, mutations, decompiled: Boolean(recovered), abc_equivalence: false}));
