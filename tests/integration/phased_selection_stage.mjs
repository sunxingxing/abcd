// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = async path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
const nullish = value => value === null || value === undefined;
function model(target, source, seed, other) {
  const saved = nullish(seed) ? '' : seed;
  const read = () => {
    if (nullish(source)) return undefined;
    const items = source.items;
    if (nullish(items)) return undefined;
    const item = items[0];
    if (nullish(item)) return undefined;
    return item.name;
  };
  try {
    let object;
    try { object = target.parse(); }
    catch { object = target.fallback; }
    const method = target.method;
    const first = nullish(seed) ? '' : seed;
    const value = read();
    const second = nullish(value) ? '' : value;
    const third = object.code;
    object.field = Reflect.apply(method, target, [first, second, third]);
    object.next = read();
    return other[0];
  } catch { return saved; }
}
function observe(fn) {
  const rows = [];
  for (let stop = 0; stop < 7; ++stop) for (let value = 0; value < 8; ++value)
  for (let fail = 0; fail < 16; ++fail) for (const fallback of [false, true]) {
    const token = {}, fault = {}, returned = {};
    const values = [undefined, null, false, 0, -0, NaN, '', token];
    const encode = v => v === token ? 'token' : v === fault ? 'fault' : v === returned ? 'returned' :
      v === undefined ? 'undefined' : Number.isNaN(v) ? 'NaN' : Object.is(v, -0) ? '-0' : v;
    const trace = []; let count = 0, reads = 0;
    const touch = (...args) => { trace.push(args.map(encode)); if (++count === fail) throw fault; };
    const object = {
      get code() { touch('code'); return token; },
      set field(v) { touch('field', v); },
      set next(v) { touch('next', v); },
    };
    const target = {
      parse() { touch('parse'); if (fallback) throw fault; return object; },
      get fallback() { touch('fallback'); return object; },
      get method() { touch('method'); return function(a, b, c) {
        touch('call', this === target, a, b, c); return returned;
      }; },
    };
    const item = { get name() { touch('name'); return reads++ ? token : values[value]; } };
    const items = { get 0() { touch('item'); return stop === 5 ? null : stop === 6 ? undefined : item; } };
    const sourceObject = { get items() { touch('items'); return stop === 3 ? null : stop === 4 ? undefined : items; } };
    const source = stop === 1 ? null : stop === 2 ? undefined : sourceObject;
    const other = { get 0() { touch('after'); return returned; } };
    rows.push([trace, encode(fn(target, source, values[value], other))]);
  }
  return rows;
}
const expected = observe(model);
assert.deepEqual(observe(original.attempt), expected);
if (candidate) assert.deepEqual(observe(candidate.attempt), expected);
assert.notDeepEqual(observe((target, source, seed, other) => model(target, source, undefined, other)), expected);
assert.notDeepEqual(observe((target, source, seed, other) => {
  try { other[0]; } catch { return seed; }
  return model(target, source, seed, other);
}), expected);
console.log(JSON.stringify({cases: expected.length, mutants: 2, decompiled: !!candidate}));
