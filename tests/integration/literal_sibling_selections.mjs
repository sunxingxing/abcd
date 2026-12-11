// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = async path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
function selected(source, key) {
  const receiver = source[key];
  let value;
  if (receiver !== null && receiver !== undefined) {
    const method = receiver.read;
    value = Reflect.apply(method, receiver, []);
  }
  return value === null || value === undefined ? 0 : value;
}
function model(target, source) {
  const method = target.method;
  const left = selected(source, 'first');
  const right = selected(source, 'second');
  return Reflect.apply(method, target, [{value: left - right + 1}]);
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
    const target = {get method() { touch('method'); return function(object) {
      touch('call', this === target, object.value); return object.value;
    }; }};
    const read = (name, value) => {
      touch(name);
      if (mutate) Object.defineProperty(target, 'method', {value() { touch('replacement'); return 99; }});
      if (!boxed && (value === null || value === undefined)) return value;
      const receiver = {get read() {
        touch('read', name);
        return function() {
          touch('invoke', name, this === receiver);
          return boxed ? {[Symbol.toPrimitive](hint) { touch('coerce', name, hint); return value; }} : value;
        };
      }};
      return receiver;
    };
    const source = {get first() { return read('first', a); }, get second() { return read('second', b); }};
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
  const object = {value: (source.first?.read() ?? 0) - (source.second?.read() ?? 0) + 1};
  return target.method(object);
}), expected);
assert.notDeepEqual(observe((target, source) => {
  const method = target.method;
  const right = selected(source, 'second');
  const left = selected(source, 'first');
  return Reflect.apply(method, target, [{value: left - right + 1}]);
}), expected);
console.log(JSON.stringify({cases: expected.length, mutants: 2, decompiled: !!candidate}));
