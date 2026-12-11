// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for short-circuit if/else conditions inside a try whose
// arms both leave the try: every condition read, the chosen arm, exceptions
// from conditions and arms, and the catch.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const m = await load(path), out = [], log = [];
  const fn = (name, result) => (...a) => { log.push([name, a.length]); if (result === 'throw') throw new Error(name); return result; };
  const traced = (name, value) => value === 'throw' ? {get [name]() { log.push(`get ${name}`); throw new Error(name); }}
      : {get [name]() { log.push(`get ${name}`); return value; }};
  const run = (label, f) => {
    log.length = 0; let result;
    try { result = f(); } catch (e) { result = ['throw', e.message]; }
    out.push([label, typeof result === 'object' && result !== null && !Array.isArray(result) ? 'obj' : result, log.slice()]);
  };
  const values = [undefined, null, 0, '', 'v', 3, 'throw'];
  for (const v of values) for (const arm of [1, 'throw']) {
    run('both', () => m.both(v === 'throw' ? traced('length', 'throw') : v === 3 ? traced('length', 3) : v, fn('L', arm), fn('W', arm), fn('E', 0)));
    run('either', () => m.either(v === 'throw' ? 0 : v, traced('ok', v), fn('L', arm), fn('W', arm), fn('E', 0)));
    run('triple', () => m.triple(v, traced('x', v), fn('c', v === 'throw' ? 'throw' : v), fn('L', arm), fn('W', arm)));
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: original.length}));
