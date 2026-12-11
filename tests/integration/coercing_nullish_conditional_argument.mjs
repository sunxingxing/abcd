// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = async path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
function model(target, source, fallback, other, alternate) {
  const method = target.method;
  let value = source.field;
  if (value === undefined || value === null) value = fallback.field;
  const comparison = other.field;
  const argument = value == comparison ? '' : alternate.field;
  return Reflect.apply(method, target, [argument]);
}
function observe(fn) {
  const rows = [];
  for (let sourceValue = 0; sourceValue < 8; ++sourceValue)
  for (let compared = 0; compared < 8; ++compared)
  for (let fail = 0; fail < 10; ++fail) for (const mutate of [false, true]) {
    const token = {}, answer = {}, fault = {}, trace = [];
    const values = [undefined, null, false, 0, -0, NaN, '', token];
    const encode = v => v === token ? 'token' : v === answer ? 'answer' : v === fault ? 'fault' :
      v === undefined ? 'undefined' : Number.isNaN(v) ? 'NaN' : Object.is(v, -0) ? '-0' : v;
    let count = 0;
    const touch = (...args) => { trace.push(args.map(encode)); if (++count === fail) throw fault; };
    token[Symbol.toPrimitive] = hint => { touch('coerce', hint); return 0; };
    const target = {get method() { touch('method'); return function(value) {
      touch('call', this === target, value); return answer;
    }; }};
    const source = {get field() {
      touch('source');
      if (mutate) Object.defineProperty(target, 'method', {value() { touch('replacement'); return answer; }});
      return values[sourceValue];
    }};
    const fallback = {get field() { touch('fallback'); return token; }};
    const other = {get field() { touch('other'); return values[compared]; }};
    const alternate = {get field() { touch('alternate'); return token; }};
    let result;
    try { result = ['return', encode(fn(target, source, fallback, other, alternate))]; }
    catch (error) { result = ['throw', encode(error)]; }
    rows.push([trace, result]);
  }
  return rows;
}
const expected = observe(model);
assert.deepEqual(observe(original.attempt), expected);
if (candidate) assert.deepEqual(observe(candidate.attempt), expected);
assert.notDeepEqual(observe((target, source, fallback, other, alternate) => {
  const argument = (source.field ?? fallback.field) == other.field ? '' : alternate.field;
  return target.method(argument);
}), expected);
assert.notDeepEqual(observe((target, source, fallback, other, alternate) =>
  target.method((source.field || fallback.field) == other.field ? '' : alternate.field)), expected);
assert.notDeepEqual(observe((target, source, fallback, other, alternate) =>
  target.method((source.field ?? fallback.field) === other.field ? '' : alternate.field)), expected);
console.log(JSON.stringify({cases: expected.length, mutants: 3, decompiled: !!candidate}));
