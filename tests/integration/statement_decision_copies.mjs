// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle: a loop whose condition's false edge is the back edge.
// Loop indexes, getter and eq calls are logged in order.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const value = v => v === null ? null : {v, eq(other) { log.push(['eq', v, other?.v]); return other?.v === v; }};
let log = [];
const lists = [[], [null], [1], [1, 2], [null, 1], [1, null], [2, 2, 3], [null, null], [3, 1, null, 2]];
const observe = async path => {
  const {f} = await load(path), out = [];
  for (const items of lists) for (const others of lists) for (const limit of [0, 1, 2, 9]) {
    log = [];
    const x = {items: items.map(value), limit, done() { log.push(['done']); return 7; }, get(i) { log.push(['get', i]); return i < others.length ? value(others[i]) : null; }};
    out.push([items, others, limit, f(x), log]);
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.equal(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
