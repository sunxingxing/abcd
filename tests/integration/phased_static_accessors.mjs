// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = async path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
function observe(api) {
  const rows = [];
  const first = api.make(), second = api.make();
  for (const cls of [api.Flags, first, second]) {
    const descriptor = Object.getOwnPropertyDescriptor(cls, 'state');
    rows.push([cls.state.enabled, cls.state.disabled, cls.state === cls.values,
      descriptor.enumerable, descriptor.configurable,
      typeof descriptor.get, typeof descriptor.set,
      Object.getOwnPropertyDescriptor(cls, 'values').writable,
      Object.getPrototypeOf(cls.prototype) === Object.prototype]);
    const replacement = {value: 42};
    cls.state = replacement;
    rows.push([cls.values === replacement, cls.state === replacement]);
    const receiver = {};
    const next = {other: true};
    Reflect.apply(descriptor.set, receiver, [next]);
    rows.push([cls.values === next, Reflect.apply(descriptor.get, receiver, []) === next,
      Object.keys(receiver)]);
  }
  rows.push([first !== second, first.values !== second.values]);
  return rows;
}
const expected = observe(original);
const group = [[true, false, true, false, true, 'function', 'function', true, true],
  [true, true], [true, true, []]];
assert.deepEqual(expected, [...group, ...group, ...group, [true, true]]);
if (candidate) assert.deepEqual(observe(candidate), expected);
console.log(JSON.stringify({cases: expected.length, decompiled: !!candidate}));
