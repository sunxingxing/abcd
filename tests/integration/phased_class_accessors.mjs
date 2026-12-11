// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for accessor/static-field classes in phased module
// entries: descriptors, accessor behavior, static values and module state.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const shape = C => Reflect.ownKeys(C.prototype).map(k => {
  const d = Object.getOwnPropertyDescriptor(C.prototype, k);
  return [String(k), typeof d.get, typeof d.set, d.enumerable, d.configurable];
});
const observe = async path => {
  const m = await load(path);
  const r = new m.Result(); r.extra = 1;
  const before = [r.size, r.ok];
  r.size = 5;
  return {
    result: [shape(m.Result), m.Result.SUCCESS, before, r.size, r.ok, r.extra],
    plain: [shape(m.Plain), m.Plain.k, new m.Plain().name],
    state: m.state.slice(),
  };
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: 3}));
