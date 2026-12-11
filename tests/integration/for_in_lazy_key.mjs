// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = async path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
const keys = ['first', 'second', 'inherited'];
function model(target, source, enabled) {
  const result = [];
  for (const key of keys) {
    let selected = false;
    if (enabled) {
      const left = target[key];
      if (typeof left === 'object') selected = typeof source[key] === 'object';
    }
    if (selected) result.push(key);
    else target[key] = source[key];
  }
  return result;
}
function observe(select) {
  const rows = [];
  for (const enabled of [false, true, 0, '', null, {}])
  for (const kind of ['object', 'array', 'null', 'number', 'undefined', 'changing'])
  for (const rhs of [{}, [], null, 0, undefined])
  for (let fail = 0; fail <= 12; ++fail) {
    const trace = [], fault = {};
    let calls = 0;
    const mark = name => { trace.push(name); if (++calls === fail) throw fault; };
    const target = {}, proto = {}, source = Object.create(proto);
    for (const key of keys) {
      let reads = 0;
      Object.defineProperty(target, key, {get() {
        mark('target:' + key); ++reads;
        if (kind === 'changing') return reads === 1 ? {} : 0;
        return ({object: {}, array: [], null: null, number: 3, undefined})[kind];
      }, set(value) { mark('set:' + key); trace.push(['stored', value === rhs]); }});
      Object.defineProperty(key === 'inherited' ? proto : source, key, {enumerable: true,
        get() { mark('source:' + key); return rhs; }});
    }
    Object.defineProperty(source, 'hidden', {value: 1, enumerable: false});
    let result;
    try { result = ['return', select(target, source, enabled)]; }
    catch (error) { result = ['throw', error === fault ? 'fault' : error.name]; }
    rows.push([trace, result]);
  }
  return rows;
}
const expected = observe(model);
assert.deepEqual(observe(original.select), expected);
if (candidate) assert.deepEqual(observe(candidate.select), expected);
const mutants = [
  (target, source, enabled) => model(target, source, !enabled),
  (target, source, enabled) => { for (const key of keys) source[key]; return model(target, source, enabled); },
  (target, source, enabled) => {
    const out = [];
    for (const key of keys) {
      if (enabled && typeof target[key] === 'object') {
        const rhs = source[key];
        if (typeof rhs === 'object') out.push(key); else target[key] = rhs;
      } else target[key] = source[key];
    }
    return out;
  }
];
for (const mutant of mutants) assert.notDeepEqual(observe(mutant), expected);
console.log(JSON.stringify({cases: expected.length, mutants: mutants.length, decompiled: !!candidate}));
