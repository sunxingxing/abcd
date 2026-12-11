// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = async path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
function model(read, write, replaced = false) {
  const object = {};
  Object.defineProperties(object, {
    head: {value: 1, writable: true, enumerable: true, configurable: true},
    value: {get() { return Reflect.apply(read, this, []); }, set(next) { Reflect.apply(write, this, [next]); }, enumerable: true, configurable: true},
    readonly: {get() { return Reflect.apply(read, this, []); }, enumerable: true, configurable: true},
    tail: {value: 2, writable: true, enumerable: true, configurable: true}
  });
  if (replaced) {
    // Reorder the model's creation independently of literal source syntax.
    // Updating one descriptor component must retain the other component.
    const reordered = {};
    const descriptors = Object.getOwnPropertyDescriptors(object);
    for (const key of ['head', 'value', 'tail', 'readonly'])
      Object.defineProperty(reordered, key, descriptors[key]);
    const get = descriptors.value.get;
    Object.defineProperty(reordered, 'value', {get: function() { throw new Error('replaced getter'); }});
    Object.defineProperty(reordered, 'value', {get});
    return reordered;
  }
  return object;
}
function observe(fn) {
  const rows = [];
  for (const value of [undefined, null, false, 0, -0, NaN, '', {}])
  for (let fail = 0; fail < 5; ++fail) {
    const trace = [], fault = {};
    let calls = 0, object;
    const read = function() { trace.push(['get', this === object]); if (++calls === fail) throw fault; return value; };
    const write = function(next) { trace.push(['set', this === object, Object.is(next, value)]); if (++calls === fail) throw fault; };
    try {
      object = fn(read, write);
      const descriptors = ['value', 'readonly'].map(key => {
        const d = Object.getOwnPropertyDescriptor(object, key);
        return [d.enumerable, d.configurable, 'value' in d, typeof d.get, typeof d.set, d.get?.length, d.set?.length];
      });
      const result = [trace.length, Reflect.ownKeys(object), descriptors, object.head, object.tail];
      for (const action of [() => object.value, () => { object.value = value; return value; }, () => object.readonly]) {
        try { result.push(['return', Object.is(action(), value)]); }
        catch (error) { result.push(['throw', error === fault ? 'fault' : error.name]); }
      }
      const second = fn(read, write);
      result.push(object !== second,
        Object.getOwnPropertyDescriptor(object, 'value').get !== Object.getOwnPropertyDescriptor(second, 'value').get);
      rows.push([trace, result]);
    } catch (error) { rows.push([trace, ['construction-threw', error === fault ? 'fault' : error.name]]); }
  }
  return rows;
}
const expected = observe(model);
const replacement = observe((read, write) => model(read, write, true));
assert.deepEqual(observe(original.replace), replacement);
if (candidate) assert.deepEqual(observe(candidate.replace), replacement);
assert.deepEqual(observe(original.create), expected);
if (candidate) assert.deepEqual(observe(candidate.create), expected);
assert.notDeepEqual(observe((read, write) => ({head: 1, value: read(), readonly: read(), tail: 2})), expected);
assert.notDeepEqual(observe((read, write) => ({head: 1, get value() { return read(); }, set value(next) { write(next); }, get readonly() { return read(); }, tail: 2})), expected);
assert.notDeepEqual(observe((read, write) => {
  const object = model(read, write);
  Object.defineProperty(object, 'value', {enumerable: false});
  return object;
}), expected);
assert.notDeepEqual(observe((read, write) => {
  const object = model(read, write, true);
  Object.defineProperty(object, 'value', {set: undefined});
  return object;
}), replacement);
console.log(JSON.stringify({cases: expected.length + replacement.length, mutants: 4, decompiled: !!candidate}));
