// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = async path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
function observe(api) {
  if (api.Held) return [api.Held.read() === api.Held.values, api.Held.values.read(),
    Object.keys(api.Held.values)];
  const first = api.make(), second = api.make();
  const rows = [api.Flags.values, api.Flags.empty,
    api.Flags.read() === api.Flags.values, first.read() === first.values,
    first !== second, first.values !== second.values,
    Object.keys(api.Flags.values), Object.getOwnPropertyDescriptor(api.Flags, 'values')];
  first.values.enabled = false;
  rows.push(first.read().enabled, second.read().enabled, api.Flags.values.enabled);
  return rows;
}
const expected = observe(original);
if (original.Held) assert.deepEqual(expected, [true, 1, ['read']]);
else {
assert.deepEqual(expected.slice(0, 7), [
  {enabled: true, disabled: false, count: 17, label: 'flags', absent: null},
  undefined, true, true, true, true, ['enabled', 'disabled', 'count', 'label', 'absent']]);
assert.deepEqual(expected.slice(8), [false, true, true]);
}
if (candidate) assert.deepEqual(observe(candidate), expected);
console.log(JSON.stringify({cases: expected.length, decompiled: !!candidate}));
