// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for a short-circuit `if` that ends a try body in a loop.
// The callback logs every call and can throw on a chosen call.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const mod = await load(path);
  const out = [];
  for (const name of Object.keys(mod).sort())
    for (const a of [0, 1]) for (const b of [0, 1]) for (const n of [0, 1, 3]) for (const failAt of [-1, 0, 1, 2]) {
      const log = [];
      let calls = 0;
      const g = v => { log.push(v); if (calls++ === failAt) throw new Error('g'); };
      let result;
      try { result = ['value', mod[name](g, a, b, n)]; } catch (e) { result = ['throw', e.message]; }
      out.push([name, a, b, n, failAt, result, log]);
    }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.equal(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
