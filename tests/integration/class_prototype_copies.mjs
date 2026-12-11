// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

let cases = 0;
for (const file of process.argv.slice(2)) {
  const {make} = await import('data:text/javascript;base64,' + readFileSync(file).toString('base64'));
  const names = [];
  const Counter = make(name => {
    names.push(name);
    return 19;
  });
  assert.deepEqual(names, ['Counter']);
  assert.deepEqual(Counter.observed, [Counter, 19, undefined]);
  assert.deepEqual(Reflect.ownKeys(Counter.prototype), ['constructor', 'level', 'show']);
  const level = Object.getOwnPropertyDescriptor(Counter.prototype, 'level');
  assert.deepEqual([level.get.name, level.set.name, level.enumerable, level.configurable],
    ['get level', 'set level', false, true]);
  const counter = new Counter();
  counter.level = 4;
  assert.deepEqual(counter.show(), [Counter, 19, 4]);
  assert.equal(counter.value, 4);

  const failure = {};
  assert.throws(() => make(name => {
    assert.equal(name, 'Counter');
    throw failure;
  }), error => error === failure);
  cases += 7;
}
console.log(JSON.stringify({decompiled: process.argv.length > 3, cases}));
