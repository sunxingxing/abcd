// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle: results and errors of receiver calls on a value
// reassigned inside a try, for every normal and exceptional path.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const run = f => { try { return ['ok', f()]; } catch (e) { return ['throw', e.constructor.name]; } };
const observe = async path => {
  const m = await load(path);
  const custom = {map(f) { return ['custom', this === custom, f(3)]; }};
  return [
    ...['[1,2]', 'bad', '"str"'].map(s => run(() => m.reparse(s))),
    run(() => m.reparse([4, 5])), run(() => m.reparse(custom)), run(() => m.reparse(null)),
    run(() => m.guarded(['a'], s => s.concat('b'))), run(() => m.guarded(['a'], () => { throw new Error('boom'); })),
    run(() => m.guarded(['a'], () => ({join(sep) { return this.tag + sep; }, tag: 'own'}))),
  ];
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: original.length}));
