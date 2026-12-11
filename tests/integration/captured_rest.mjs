// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = async path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
function model(head) {
  const items = Array.prototype.slice.call(arguments, 1);
  return () => [head, items];
}
function observe(fn) {
  const rows = [];
  for (const count of [0, 1, 2, 200, 201, 400, 800])
  for (let mode = 0; mode < 8; ++mode) {
    const object = {}, head = {}, changed = {};
    const choices = [undefined, null, false, 0, -0, NaN, '', object];
    const args = Array.from({length: count}, (_, i) => choices[(i + mode) % choices.length]);
    try {
      const closure = fn(head, ...args), other = fn(head, ...args);
      const first = closure(), second = closure(), separate = other();
      const array = first[1];
      const row = [closure !== other, closure.length, first !== second,
        first[0] === head, Array.isArray(array), array.length,
        array === second[1], array !== separate[1],
        args.every((v, i) => Object.is(array[i], v))];
      array.push(changed);
      row.push(closure()[1] === array, closure()[1][count] === changed,
        other()[1].length === count);
      array[0] = changed;
      row.push(closure()[1][0] === changed, Object.is(args[0], choices[mode]) || count === 0);
      rows.push(row);
    } catch (e) { rows.push(['throw', e.name]); }
  }
  // No arguments still allocate an empty rest array and leave head undefined.
  const empty = fn()();
  rows.push([empty[0] === undefined, Array.isArray(empty[1]), empty[1]?.length]);
  return rows;
}
const expected = observe(model);
for (const name of ['capture', 'captureTry']) {
  assert.equal(original[name].length, 1);
  assert.deepEqual(observe(original[name]), expected);
  if (candidate) {
    assert.equal(candidate[name].length, 1);
    assert.deepEqual(observe(candidate[name]), expected);
  }
}
assert.notDeepEqual(observe((head, item) => () => [head, item]), expected);
assert.notDeepEqual(observe((head, ...items) => () => [head, items.slice()]), expected);
let shared;
assert.notDeepEqual(observe((head, ...items) => {
  shared = items;
  return () => [head, shared];
}), expected);
assert.notDeepEqual(observe(function(head) {
  const items = Array.prototype.slice.call(arguments);
  return () => [head, items];
}), expected);
console.log(JSON.stringify({cases: expected.length * 2, mutants: 4, decompiled: !!candidate}));
