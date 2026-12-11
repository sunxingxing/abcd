// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for static initializers that read their own class in
// modules and functions with a user try or await.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const mod = await load(path);
  const out = [];
  out.push(['log', [...mod.log]]);
  const c = mod.Counter;
  out.push(['counter', c.name, c.start, c.next, c.label, c.same, c.self === c, c.seen]);
  out.push(['bump', c.bump(), c.next, new c().value(), mod.make()]);
  out.push(['keys', Object.keys(c), Object.getOwnPropertyNames(c.prototype), mod.make.length]);
  c.next = 100;
  out.push(['rewritten', c.bump(), mod.make()]);
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
