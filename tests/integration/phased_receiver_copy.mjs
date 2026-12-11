// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = async path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
function model(left, right, flag) {
  let base;
  try { base = left(); } catch { base = right; }
  const method = base.method;
  return Reflect.apply(method, base, [left, right, flag, 4]);
}
function observe(fn) {
  const rows = [];
  for (const fallback of [false, true]) for (const getterFault of [false, true])
  for (const callFault of [false, true]) for (const mutate of [false, true])
  for (const flag of [undefined, null, false, 0, '', 'value']) {
    const trace = [], fault = {}, answer = {};
    let object;
    const left = () => { trace.push('left'); if (fallback) throw fault; return object; };
    const make = label => ({get method() {
      trace.push([label, 'get']);
      if (getterFault) throw fault;
      if (mutate) object = right;
      return function(a, b, c, d) {
        trace.push([label, 'call', this === object, this === right, a === left, b === right, c, d]);
        if (callFault) throw fault;
        return answer;
      };
    }});
    object = make('left'); const right = make('right');
    let result;
    try { result = fn(left, right, flag) === answer ? 'answer' : 'wrong'; }
    catch (e) { result = e === fault ? 'fault' : 'wrong-error'; }
    rows.push([trace, result]);
  }
  return rows;
}
const expected = observe(model);
assert.deepEqual(observe(original.attempt), expected);
if (candidate) assert.deepEqual(observe(candidate.attempt), expected);
assert.notDeepEqual(observe((left, right, flag) => {
  let base; try { base = left(); } catch { base = right; }
  return Reflect.apply(base.method, right, [left, right, flag, 4]);
}), expected);
assert.notDeepEqual(observe((left, right, flag) => {
  try { return model(left, right, flag); } catch { return right; }
}), expected);
console.log(JSON.stringify({cases: expected.length, mutants: 2, decompiled: !!candidate}));
