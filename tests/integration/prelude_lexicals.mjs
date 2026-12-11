// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for exported functions that read later-stored exported
// declarations, created in a hoisting prelude that also stores non-exported
// declarations into the module environment: results, module state reuse
// across calls, and errors from bad inputs.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const m = await load(path), out = [];
  const run = (label, f) => {
    let result;
    try { result = f(); } catch (e) { result = ['throw', e.constructor.name]; }
    out.push([label, result]);
  };
  for (const bytes of [[], [1], [2, 5, 7], [0, 0, 9, 4]]) {
    run('decode', () => m.decode(bytes));
    run('encode', () => m.encode(bytes));
    run('give', () => m.give({bytes: [8, 8, 8, 8, 8], offset: 3, limit: 4}));
    run('encode-reused', () => m.encode(bytes));
    run('zdecode', () => m.zdecode({bytes, offset: 1, limit: bytes.length}));
    const bb = {bytes: [9], offset: 0, limit: 1};
    run('zencode', () => [m.zencode(bytes, bb), bb.bytes.slice(), bb.limit]);
  }
  run('decode-null', () => m.decode(null));
  run('encode-null', () => m.encode(null));
  run('zdecode-getter', () => m.zdecode({get offset() { throw new RangeError('o'); }, limit: 1}));
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
