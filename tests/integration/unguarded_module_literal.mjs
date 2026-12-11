// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {dirname, join} from 'node:path';
const url = text => 'data:text/javascript;base64,' + Buffer.from(text).toString('base64');
const dependencyUrl = url(readFileSync(join(dirname(process.argv[2]), 'dependency.js'), 'utf8'));
const dependency = await import(dependencyUrl);
const load = async path => import(url(readFileSync(path, 'utf8').replace(/(['"])\.\/dependency\.js\1/g, JSON.stringify(dependencyUrl))));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
function model(target, source) {
  const method = target.method;
  const first = source.first;
  const binding = dependency.value;
  const value = binding.item;
  const last = source.last;
  return Reflect.apply(method, target, [{first, value, last}]);
}
function observe(fn) {
  const rows = [];
  for (const value of [undefined, null, false, 0, -0, NaN, '', 9])
  for (let fail = 0; fail < 8; ++fail)
  for (const mutate of [false, true]) for (const replace of [false, true]) {
    const fault = {}, trace = [];
    const encode = v => v === fault ? 'fault' : v === undefined ? 'undefined' :
      Number.isNaN(v) ? 'NaN' : Object.is(v, -0) ? '-0' : v;
    let count = 0;
    const touch = (...args) => { trace.push(args.map(encode)); if (++count === fail) throw fault; };
    const target = {get method() { touch('method'); return function(object) {
      touch('call', this === target, object.first, object.value, object.last); return object.value;
    }; }};
    dependency.setValue({get item() { touch('old-item'); return 99; }});
    const source = {get first() {
      touch('first');
      if (mutate) Object.defineProperty(target, 'method', {value() { touch('replacement'); return 88; }});
      if (replace) dependency.setValue({get item() {
        touch('new-item'); dependency.setValue({item: 77}); return value;
      }});
      return value;
    }, get last() { touch('last'); return value; }};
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
  const object = {first: source.first, value: dependency.value.item, last: source.last};
  return target.method(object);
}), expected);
assert.notDeepEqual(observe((target, source) => {
  const method = target.method, saved = dependency.value;
  const object = {first: source.first, value: saved.item, last: source.last};
  return Reflect.apply(method, target, [object]);
}), expected);
console.log(JSON.stringify({cases: expected.length, mutants: 2, decompiled: !!candidate}));
