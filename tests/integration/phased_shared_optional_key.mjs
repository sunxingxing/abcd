// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = async path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
const apply = Reflect.apply;
function model(target, source, other, tail, first) {
  try {
    const fn = target.method;
    const initial = first === null || first === undefined ? '' : first;
    let value;
    if (source !== null && source !== undefined) {
      const items = source.items;
      if (items !== null && items !== undefined) {
        const item = items[0];
        if (item !== null && item !== undefined) value = item.name;
      }
    }
    const selected = value === null || value === undefined ? '' : value;
    const last = tail.field;
    apply(fn, target, [initial, selected, last]);
    return other[0];
  } catch (error) { return error; }
}
function observe(fn) {
  const rows = [];
  for (let stop = 0; stop < 7; ++stop) for (let value = 0; value < 8; ++value)
  for (let fail = 0; fail < 8; ++fail) for (const mutate of [false, true]) {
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
    const items = { get 0() { touch('item'); return stop === 5 ? null : stop === 6 ? undefined : item; }};
    const object = { get items() { touch('items'); return stop === 3 ? null : stop === 4 ? undefined : items; }};
    const source = stop === 1 ? null : stop === 2 ? undefined : object;
    const tail = { get field() {
      touch('tail');
      if (mutate) Object.defineProperty(target, 'method', {value() { touch('replacement'); }});
      return last;
    }};
    const other = { get 0() { touch('after'); return returned; } };
    rows.push([trace, encode(fn(target, source, other, tail, values[value]))]);
  }
  return rows;
}
const expected = observe(model);
assert.deepEqual(observe(original.attempt), expected);
if (candidate) assert.deepEqual(observe(candidate.attempt), expected);
function earlyRead(target, source, other, tail, first) {
  try { const answer = other[0]; target.method(first ?? '', source?.items?.[0]?.name ?? '', tail.field); return answer; }
  catch (error) { return error; }
}
function truthyDefault(target, source, other, tail, first) {
  try { target.method(first || '', source?.items?.[0]?.name || '', tail.field); return other[0]; }
  catch (error) { return error; }
}
for (const mutant of [earlyRead, truthyDefault]) assert.notDeepEqual(observe(mutant), expected);
console.log(JSON.stringify({cases: expected.length, mutants: 2, decompiled: !!candidate}));
