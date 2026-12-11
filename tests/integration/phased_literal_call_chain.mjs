// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = async path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
function model(target, source, value, done, failed) {
  try {
    const method = target.method;
    const object = {first: value};
    object.second = source === null || source === undefined ? undefined : source.field;
    const first = Reflect.apply(method, target, [object]);
    const then = first.then;
    const second = Reflect.apply(then, first, [done]);
    const caught = second.catch;
    return Reflect.apply(caught, second, [failed]);
  } catch (error) { return error; }
}
function observe(fn) {
  const rows = [];
  for (const stop of [0, 1, 2]) for (let value = 0; value < 8; ++value)
  for (let fail = 0; fail < 8; ++fail) for (const mutate of [false, true]) {
    const token = {}, fault = {}, answer = {}, trace = [];
    const values = [undefined, null, false, 0, -0, NaN, '', token];
    const encode = v => v === token ? 'token' : v === fault ? 'fault' : v === answer ? 'answer' :
      v === undefined ? 'undefined' : Number.isNaN(v) ? 'NaN' : Object.is(v, -0) ? '-0' : v;
    let count = 0;
    const touch = (...args) => { trace.push(args.map(encode)); if (++count === fail) throw fault; };
    const done = () => {}, failed = () => {};
    const second = {get catch() { touch('catch-get'); return function(callback) {
      touch('catch-call', this === second, callback === failed); return answer;
    }; }};
    const first = {get then() { touch('then-get'); return function(callback) {
      touch('then-call', this === first, callback === done); return second;
    }; }};
    const target = {get method() { touch('method-get'); return function(object) {
      touch('method-call', this === target, object.first, object.second,
        Object.keys(object).join(','), Object.getPrototypeOf(object) === Object.prototype);
      return first;
    }; }};
    const source = stop === 1 ? null : stop === 2 ? undefined : {get field() {
      touch('field');
      if (mutate) Object.defineProperty(target, 'method', {value() { touch('replacement'); return first; }});
      return values[value];
    }};
    rows.push([trace, encode(fn(target, source, values[value], done, failed))]);
  }
  return rows;
}
const expected = observe(model);
assert.deepEqual(observe(original.attempt), expected);
if (candidate) assert.deepEqual(observe(candidate.attempt), expected);
assert.notDeepEqual(observe((target, source, value, done, failed) => {
  try {
    const object = {first: value, second: source?.field};
    return target.method(object).then(done).catch(failed);
  } catch (error) { return error; }
}), expected);
assert.notDeepEqual(observe((target, source, value, done, failed) => {
  try {
    const method = target.method;
    return Reflect.apply(method, source, [{first: value, second: source?.field}]).then(done).catch(failed);
  } catch (error) { return error; }
}), expected);
console.log(JSON.stringify({cases: expected.length, mutants: 2, decompiled: !!candidate}));
