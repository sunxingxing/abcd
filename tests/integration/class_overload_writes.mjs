// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {stripTypeScriptTypes} from 'node:module';
const load = async path => {
  const text = readFileSync(path, 'utf8');
  const source = path.endsWith('.ts') ? stripTypeScriptTypes(text, {mode: 'strip'}) : text;
  return import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'));
};
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
class Model {
  get state() { return 1; }
  run(value) { return [this, value]; }
  other() { return 2; }
  static get state() { return 3; }
  static run(value) { return [this, value]; }
  static other() { return 4; }
}
function observe(C) {
  const rows = [], object = {};
  rows.push(Reflect.ownKeys(C.prototype));
  for (const key of ['state', 'run', 'other']) {
    const d = Object.getOwnPropertyDescriptor(C.prototype, key);
    rows.push([key, d.enumerable, d.configurable, d.writable, typeof d.get,
      typeof d.set, typeof d.value, d.value?.name, d.value?.length]);
  }
  for (const value of [undefined, null, false, 0, -0, NaN, 'text', object])
  for (const receiver of [undefined, null, object, new C()]) {
    try {
      const result = Reflect.apply(C.prototype.run, receiver, [value]);
      rows.push([Array.isArray(result), result.length, result[0] === receiver, Object.is(result[1], value)]);
    } catch (error) { rows.push(['throw', error.name]); }
  }
  const first = new C(), second = new C();
  rows.push([first.state, first.other(), first.run === second.run,
    first.run !== C.prototype, Reflect.ownKeys(first), C.prototype.run.prototype === undefined]);
  try { Reflect.construct(C.prototype.run, []); rows.push('constructible'); }
  catch (error) { rows.push(error.name); }
  rows.push(Reflect.ownKeys(C));
  for (const key of ['state', 'run', 'other']) {
    const d = Object.getOwnPropertyDescriptor(C, key);
    rows.push(d && [key, d.enumerable, d.configurable, d.writable, typeof d.get,
      typeof d.set, typeof d.value, d.value?.name, d.value?.length]);
  }
  for (const value of [undefined, null, false, 0, -0, NaN, 'text', object])
  for (const receiver of [undefined, null, object, C]) {
    try {
      const result = Reflect.apply(C.run, receiver, [value]);
      rows.push([Array.isArray(result), result.length, result[0] === receiver, Object.is(result[1], value)]);
    } catch (error) { rows.push(['throw', error.name]); }
  }
  rows.push([C.state, C.other?.(), C.run !== C.prototype.run]);
  try { Reflect.construct(C.run, []); rows.push('constructible'); }
  catch (error) { rows.push(error.name); }
  return rows;
}
const expected = observe(Model);
for (const name of ['Example', 'Wrapped']) {
  assert.deepEqual(observe(original[name]), expected);
  if (candidate) assert.deepEqual(observe(candidate[name]), expected);
}
class WrongOrder { get state() { return 1; } other() { return 2; } run(value) { return [this, value]; } }
for (const key of ['state', 'run', 'other']) Object.defineProperty(WrongOrder, key, Object.getOwnPropertyDescriptor(Model, key));
assert.notDeepEqual(observe(WrongOrder), expected);
class Enumerable { get state() { return 1; } run(value) { return [this, value]; } other() { return 2; } }
for (const key of ['state', 'run', 'other']) Object.defineProperty(Enumerable, key, Object.getOwnPropertyDescriptor(Model, key));
Object.defineProperty(Enumerable.prototype, 'run', {enumerable: true});
assert.notDeepEqual(observe(Enumerable), expected);
class WrongValue { get state() { return 1; } run(value) { return value; } other() { return 2; } }
for (const key of ['state', 'run', 'other']) Object.defineProperty(WrongValue, key, Object.getOwnPropertyDescriptor(Model, key));
assert.notDeepEqual(observe(WrongValue), expected);
const staticRun = Object.getOwnPropertyDescriptor(Model, 'run');
try {
  Object.defineProperty(Model, 'run', {...staticRun, enumerable: true});
  assert.notDeepEqual(observe(Model), expected);
} finally { Object.defineProperty(Model, 'run', staticRun); }
console.log(JSON.stringify({cases: expected.length * 2, mutants: 4, decompiled: !!candidate}));
