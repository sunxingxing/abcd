// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for conditions whose && right operand holds a || with a
// computed last arm. Each property read is logged, so short-circuit order and
// the number of evaluations are compared along with the result.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const values = [0, 1, 2, 3];
const target = (log, f, g, h) => ({
  get f() { log.push('f'); return f; },
  get g() { log.push('g'); return g; },
  get h() { log.push('h'); return h; },
});
const observe = async path => {
  const mod = await load(path);
  const out = [];
  for (const name of Object.keys(mod).sort())
    for (const a of values) for (const b of values) for (const c of values) for (const f of values) for (const g of [0, 3]) {
      const log = [];
      out.push([name, a, b, c, f, g, mod[name](target(log, f, g, 5), a, b, c), log]);
    }
  return out;
};
const original = await observe(originalPath);
const emitted = await observe(emittedPath);
assert.equal(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
