// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = async path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
function model(target, source) {
  const method = target.method;
  const flag = source === null || source === undefined ? undefined : source.flag;
  let argument;
  if (flag) {
    let value = source.value;
    if (value === null || value === undefined) value = 0;
    argument = {value};
  }
  return Reflect.apply(method, target, [argument]);
}
function observe(fn) {
  const rows = [];
  for (let sourceKind = 0; sourceKind < 3; ++sourceKind)
  for (let flagIndex = 0; flagIndex < 8; ++flagIndex)
  for (let valueIndex = 0; valueIndex < 8; ++valueIndex)
  for (let fail = 0; fail < 8; ++fail) for (const mutate of [false, true]) {
    const token = {}, answer = {}, fault = {}, trace = [];
    const values = [undefined, null, false, 0, -0, NaN, '', token];
    const encode = value => value === token ? 'token' : value === answer ? 'answer' :
      value === fault ? 'fault' : value === undefined ? 'undefined' :
      Number.isNaN(value) ? 'NaN' : Object.is(value, -0) ? '-0' : value;
    let count = 0;
    const touch = (...args) => { trace.push(args.map(encode)); if (++count === fail) throw fault; };
    const target = {get method() { touch('method'); return function(argument) {
      if (argument === undefined) touch('call', this === target, 'undefined');
      else touch('call', this === target, Object.keys(argument).join(','), argument.value);
      return answer;
    }; }};
    const object = {get flag() {
      touch('flag');
      if (mutate) Object.defineProperty(target, 'method', {value() { touch('replacement'); return answer; }});
      return values[flagIndex];
    }, get value() { touch('value'); return values[valueIndex]; }};
    const source = [undefined, null, object][sourceKind];
    let result;
    try { result = ['return', encode(fn(target, source))]; }
    catch (error) { result = ['throw', encode(error)]; }
    rows.push([trace, result]);
  }
  return rows;
}
const expected = observe(model);
assert.deepEqual(observe(original.attempt), expected);
if (candidate) assert.deepEqual(observe(candidate.attempt), expected);
assert.notDeepEqual(observe((target, source) => {
  const argument = source?.flag ? {value: source.value ?? 0} : undefined;
  return target.method(argument);
}), expected);
assert.notDeepEqual(observe((target, source) =>
  target.method(source?.flag ? {value: source.value || 0} : undefined)), expected);
console.log(JSON.stringify({cases: expected.length, mutants: 2, decompiled: !!candidate}));
