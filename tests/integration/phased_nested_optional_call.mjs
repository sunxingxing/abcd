// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = async path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
const apply = Reflect.apply;
function model(target, source, key, tail, first) {
  try {
    const fn = target.method;
    let value;
    if (source !== null && source !== undefined) {
      const items = source.items;
      if (items !== null && items !== undefined) {
        const item = items[key];
        if (item !== null && item !== undefined) value = item.name;
      }
    }
    const selected = value === null || value === undefined ? '' : value;
    const last = tail.field;
    return apply(fn, target, [first, selected, last]);
  } catch (error) { return error; }
}
function observe(fn) {
  const rows = [];
  for (let stop = 0; stop < 7; ++stop) for (let value = 0; value < 8; ++value)
  for (let fail = 0; fail < 7; ++fail) for (const mutate of [false, true]) {
    const token = {}, fault = {}, first = {}, last = {}, returned = {};
    const values = [undefined, null, false, 0, -0, NaN, '', token];
    const encode = v => v === token ? 'token' : v === fault ? 'fault' : v === first ? 'first' :
      v === last ? 'last' : v === returned ? 'returned' : v === undefined ? 'undefined' :
      Number.isNaN(v) ? 'NaN' : Object.is(v, -0) ? '-0' : v;
    const trace = []; let count = 0;
    const touch = (...args) => { trace.push(args.map(encode)); if (++count === fail) throw fault; };
    const target = { get method() {
      touch('method');
      return function(a, b, c) { touch('call', this === target, a, b, c); return returned; };
    }};
    const item = { get name() { touch('name'); return values[value]; }};
    const items = { get slot() { touch('item'); return stop === 5 ? null : stop === 6 ? undefined : item; }};
    const object = { get items() { touch('items'); return stop === 3 ? null : stop === 4 ? undefined : items; }};
    const source = stop === 1 ? null : stop === 2 ? undefined : object;
    const tail = { get field() {
      touch('tail');
      if (mutate) Object.defineProperty(target, 'method', {value() { touch('replacement'); }});
      return last;
    }};
    rows.push([trace, encode(fn(target, source, 'slot', tail, first))]);
  }
  return rows;
}
const expected = observe(model);
assert.deepEqual(observe(original.attempt), expected);
if (candidate) assert.deepEqual(observe(candidate.attempt), expected);
function lateGetter(target, source, key, tail, first) {
  try { const arg = source?.items?.[key]?.name ?? ''; return target.method(first, arg, tail.field); }
  catch (error) { return error; }
}
function truthyDefault(target, source, key, tail, first) {
  try { return target.method(first, source?.items?.[key]?.name || '', tail.field); }
  catch (error) { return error; }
}
for (const mutant of [lateGetter, truthyDefault]) assert.notDeepEqual(observe(mutant), expected);
console.log(JSON.stringify({cases: expected.length, mutants: 2, decompiled: !!candidate}));
