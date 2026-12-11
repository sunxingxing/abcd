// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = async path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
function model(target, source) {
  const method = target.method;
  let argument = 0;
  if (source.a > 0) {
    const left = 1 / source.a;
    let right = 0;
    if (source.b > 0) right = (source.b - 1) * 2;
    argument = left * right / 2;
  }
  return Reflect.apply(method, target, [argument]);
}
function observe(fn) {
  const rows = [];
  for (const a of [undefined, null, false, 0, -0, NaN, 2, 4])
  for (const b of [undefined, null, false, 0, -0, NaN, 2, 4])
  for (let fail = 0; fail < 12; ++fail)
  for (const boxed of [false, true]) for (const mutate of [false, true]) {
    const fault = {}, trace = [];
    const encode = v => v === fault ? 'fault' : v === undefined ? 'undefined' :
      Number.isNaN(v) ? 'NaN' : Object.is(v, -0) ? '-0' : v;
    let count = 0;
    const touch = (...args) => { trace.push(args.map(encode)); if (++count === fail) throw fault; };
    const target = {get method() { touch('method'); return function(value) {
      touch('call', this === target, value); return value;
    }; }};
    const read = (name, value) => {
      touch(name);
      if (mutate) Object.defineProperty(target, 'method', {value() { touch('replacement'); return 99; }});
      return boxed ? {[Symbol.toPrimitive](hint) { touch('coerce', name, hint); return value; }} : value;
    };
    const source = {get a() { return read('a', a); }, get b() { return read('b', b); }};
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
  const argument = source.a > 0 ? (1 / source.a) * (source.b > 0 ? (source.b - 1) * 2 : 0) / 2 : 0;
  return target.method(argument);
}), expected);
assert.notDeepEqual(observe((target, source) => {
  const method = target.method;
  let argument = 0;
  if (source.a > 0) {
    const right = source.b > 0 ? (source.b - 1) * 2 : 0;
    argument = (1 / source.a) * right / 2;
  }
  return Reflect.apply(method, target, [argument]);
}), expected);
console.log(JSON.stringify({cases: expected.length, mutants: 2, decompiled: !!candidate}));
