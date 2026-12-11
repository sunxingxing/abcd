// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = async p => import('data:text/javascript;base64,' + readFileSync(p).toString('base64'));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
async function model(target, arg, source) {
  const keep = () => arg;
  const method = target.method;
  let value = source.value;
  if (value === null || value === undefined) value = undefined;
  await Reflect.apply(method, target, [arg, {value, keep}]);
  return keep;
}
async function observe(fn) {
  const rows = [];
  for (let value = 0; value < 8; ++value)
  for (let fail = 0; fail < 12; ++fail)
  for (let completion = 0; completion < 4; ++completion)
  for (const mutate of [false, true]) {
    const arg = {}, fault = {}, token = {}, trace = [];
    const values = [undefined, null, false, 0, -0, NaN, '', token];
    const encode = v => v === arg ? 'arg' : v === fault ? 'fault' : v === token ? 'token' :
      v === undefined ? 'undefined' : Number.isNaN(v) ? 'NaN' : Object.is(v, -0) ? '-0' : v;
    let count = 0;
    const touch = (...args) => { trace.push(args.map(encode)); if (++count === fail) throw fault; };
    const target = {get method() {
      touch('method');
      return function(first, object) {
        touch('call', this === target, first, object.value, object.keep());
        if (completion === 0) return 7;
        if (completion === 1) throw fault;
        return {get then() {
          touch('then');
          return function(resolve, reject) {
            touch('settle');
            if (completion === 2) resolve(9); else reject(fault);
          };
        }};
      };
    }};
    const source = {get value() {
      touch('value');
      if (mutate) Object.defineProperty(target, 'method', {value() { touch('replacement'); }});
      return values[value];
    }};
    let result;
    try { const keep = await fn(target, arg, source); result = ['return', encode(keep())]; }
    catch (e) { result = ['throw', encode(e)]; }
    rows.push([trace, result]);
  }
  return rows;
}
const expected = await observe(model);
assert.deepEqual(await observe(original.attempt), expected);
if (candidate) assert.deepEqual(await observe(candidate.attempt), expected);
assert.notDeepEqual(await observe(async (target, arg, source) => {
  const keep = () => arg;
  const object = {value: source.value ?? undefined, keep};
  await target.method(arg, object);
  return keep;
}), expected);
assert.notDeepEqual(await observe(async (target, arg, source) => {
  const keep = () => arg;
  await target.method(arg, {value: source.value || undefined, keep});
  return keep;
}), expected);
console.log(JSON.stringify({cases: expected.length, mutants: 2, decompiled: !!candidate}));
