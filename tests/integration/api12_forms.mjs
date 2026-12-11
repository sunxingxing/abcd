// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for API 12 bytecode forms (ISTRUE, ISFALSE,
// DEFINEFIELDBYNAME): every export over shared inputs, plus class field
// descriptors, order and per-instance initialization.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const values = [0, -0, 1, '', 'x', null, undefined, NaN, 0n, 1n, [], {}, true, false, Symbol.iterator];
const run = f => { try { return ['ok', f()]; } catch (e) { return ['throw', e.constructor.name]; } };
const observe = async path => {
  const m = await load(path);
  const out = {};
  for (const name of ['truthy', 'negate']) out[name] = values.map(v => m[name](v));
  out.branch = values.flatMap(a => values.map(b => m.branch(a, b)));
  out.scan = [[0, 0, 1], [1], 'ab', [0, '', 'x'], {0: 0, 1: 1}, null, [0, 1, 0, 1]].map(a => run(() => m.scan(a)));
  const a = new m.C(), b = new m.C();
  out.fields = Reflect.ownKeys(a).map(k => [k, Object.getOwnPropertyDescriptor(a, k)]);
  out.static = Reflect.ownKeys(m.C).filter(k => k !== 'prototype').map(k => [k, Object.getOwnPropertyDescriptor(m.C, k)]);
  a.x = 9; out.fresh = [b.x, b.y, new m.C().y, a.y];
  out.call = run(() => m.C());
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: Object.keys(original).length}));
