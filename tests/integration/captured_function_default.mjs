// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = async path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
function model(a, b, c, f) {
  if (f === undefined) f = () => a;
  return next => { a = next; return Reflect.apply(f, undefined, [a, b, c]); };
}
function observe(fn) {
  const rows = [];
  for (const initial of [undefined, null, false, 0, -0, NaN, '', 9])
  for (const next of [undefined, null, false, 0, -0, NaN, '', 7])
  for (let mode = 0; mode < 6; ++mode) for (let fail = 0; fail < 4; ++fail) {
    const b = {}, c = {}, fault = {}, trace = [];
    let calls = 0;
    const provided = function(a, second, third) {
      trace.push(['provided', this === undefined, second === b, third === c]);
      if (++calls === fail) throw fault;
      return a;
    };
    const f = [undefined, null, false, 0, '', provided][mode];
    const encode = v => v === fault ? 'fault' : v === undefined ? 'undefined' :
      Number.isNaN(v) ? 'NaN' : Object.is(v, -0) ? '-0' : v;
    let result;
    try {
      const closure = fn(initial, b, c, f);
      const other = fn(initial, b, c, f);
      result = [closure !== other, closure.length];
      for (const value of [next, initial]) {
        try { result.push(['return', encode(closure(value))]); }
        catch (e) { result.push(['throw', e === fault ? 'fault' : e.name]); }
      }
    } catch (e) { result = ['creation-threw', e === fault ? 'fault' : e.name]; }
    rows.push([trace, result]);
  }
  return rows;
}
const expected = observe(model);
assert.equal(original.attempt.length, 3);
assert.deepEqual(observe(original.attempt), expected);
if (candidate) {
  assert.equal(candidate.attempt.length, 3);
  assert.deepEqual(observe(candidate.attempt), expected);
}
assert.notDeepEqual(observe((a, b, c, f) => {
  const snapshot = a;
  if (f === undefined) f = () => snapshot;
  return next => { a = next; return Reflect.apply(f, undefined, [a,b,c]); };
}), expected);
assert.notDeepEqual(observe((a, b, c, f) => {
  if (!f) f = () => a;
  return next => { a = next; return Reflect.apply(f, undefined, [a,b,c]); };
}), expected);
console.log(JSON.stringify({cases: expected.length, mutants: 2, decompiled: !!candidate}));
