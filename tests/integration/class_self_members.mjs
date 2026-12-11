// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for classes whose static fields read the class itself
// while the class also has instance fields, or members returning method literals.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const {Combined} = await load(path);
  const out = [];
  const made = new Combined();
  out.push(['fields', made.value, made.count, Combined.base, Combined.copy, Combined.list]);
  out.push(['own', Object.getOwnPropertyNames(made), Object.getOwnPropertyNames(Combined).sort()]);
  out.push(['instance', Combined.instance instanceof Combined, Combined.instance.count,
    Combined.instance.bump(), Combined.instance.bump(), new Combined().count, Combined.name]);
  const literal = made.methods(42);
  out.push(['literal', literal.get(), literal.owner() === Combined.instance, literal.plain, Object.keys(literal)]);
  out.push(['fresh', made.methods(1).get(), made.methods(2).get()]);
  return out;
};
const original = await observe(originalPath);
const emitted = await observe(emittedPath);
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: original.length}));
