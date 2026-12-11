// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

let cases = 0;
for (const file of process.argv.slice(2)) {
  const {make} = await import('data:text/javascript;base64,' + readFileSync(file).toString('base64'));
  const children = [];
  assert.equal(make(child => children.push(child)), undefined);
  assert.equal(children.length, 800);
  const failure = {};
  const throwsOnConversion = { [Symbol.toPrimitive]() { throw failure; } };
  for (const [index, child] of children.entries()) {
    assert.equal(child.length, 0);
    assert.equal(child(), 17 * (index + 1));
    assert.equal(child(2), 2 + index);
    assert.equal(child(4), 4 * (index + 1));
    assert.equal(child(null), index);
    assert.throws(() => child(throwsOnConversion), error => error === failure);
    cases += 6;
  }
}
console.log(JSON.stringify({decompiled: process.argv.length > 3, cases}));
