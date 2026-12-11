// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for a derived rest-argument constructor whose arrows
// capture this and new.target (an environment prologue precedes
// COPYRESTARGS), created by a module entry with a top-level try: forwarded
// arguments, captured receiver/new.target, subclassing, and the try result.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async (path, mode) => {
  globalThis.__restLoad = () => { if (mode === 'throw') throw new Error('x'); return 'ok'; };
  const m = await load(path), out = [m.loaded];
  for (const args of [[], [1], [1, 2, 3]]) {
    const h = new m.Holder(...args);
    out.push([h.xs, h.lazy.get(), h instanceof m.Base, Object.keys(h)]);
  }
  class Sub extends m.Holder {}
  const s = new Sub('a', 'b');
  out.push([s.xs, s.lazy.get(), m.Holder.length, m.Holder.name]);
  try { m.Holder(); out.push('called'); } catch (e) { out.push(e.constructor.name); }
  return out;
};
let cases = 0;
for (const mode of ['ok', 'throw']) {
  const [original, emitted] = [await observe(originalPath, mode), await observe(emittedPath, mode)];
  assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original)); cases += original.length;
}
console.log(JSON.stringify({cases}));
