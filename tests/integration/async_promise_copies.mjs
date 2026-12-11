// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for async bodies with re-copied private promise
// aliases: every settlement (resolve, await rejection, thrown completion).
const [variant, originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const settle = async run => {
  try { return ['ok', await run()]; } catch (e) { return ['throw', e?.message ?? e]; }
};
const INPUTS = {
  awaited: [[async () => 1, 'b'], [async () => undefined, 'b'], [() => null, 'c'], [() => 0, 'd'],
    [async () => { throw new Error('a'); }, 'b'], [() => { throw new Error('s'); }, 'b'],
    [() => Promise.reject(new Error('r')), 'b'], [() => ({then: r => r(undefined)}), 'thenable']],
  thrown: [[undefined], [null], [0], ['x'], [new Error('e')]],
  reused: [[1, async v => v * 2], [2, v => v + 1], ['s', async v => v], [{valueOf() { throw new Error('valueOf'); }}, async v => v],
    [1, async () => { throw new Error('a'); }], [1, () => { throw new Error('s'); }], [1, () => Promise.reject(new Error('r'))],
    [1, () => ({then: r => r(9)})], [1, async () => ({valueOf() { throw new Error('sum'); }})], [null, async v => v], [undefined, async v => v], [1, async () => 'x'], ['p', async () => 'q']],
};
const observe = async path => {
  const m = await load(path), out = [];
  for (const args of INPUTS[variant]) out.push(await settle(() => m.f(...args)));
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: original.length}));
