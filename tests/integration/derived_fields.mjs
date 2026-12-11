// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for class fields initialized by derived constructors:
// own-property order and descriptors after super() with arguments, spread,
// the implicit constructor and super() in either branch.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const shape = o => Reflect.ownKeys(o).map(k => [k, Object.getOwnPropertyDescriptor(o, k)]);
const run = f => { try { return ['ok', shape(f())]; } catch (e) { return ['throw', e.constructor.name]; } };
const observe = async path => {
  const m = await load(path);
  return {
    base: run(() => new m.B(1, 2)),
    args: [run(() => new m.Args(1, 2)), run(() => new m.Args()), run(() => m.Args(1, 2))],
    spread: [run(() => new m.Spread()), run(() => new m.Spread(1, 2, 3))],
    implicit: [run(() => new m.Implicit(4, 5)), run(() => new m.Implicit())],
    branches: [run(() => new m.Branches(true)), run(() => new m.Branches(0))],
    proto: [Object.getPrototypeOf(m.Args) === m.B, new m.Spread() instanceof m.B],
  };
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: 12}));
