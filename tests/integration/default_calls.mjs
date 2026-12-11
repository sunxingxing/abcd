// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for call/construct default parameters: when each
// default runs (only for undefined), its receiver, arguments and errors.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const describe = v => typeof v === 'function' ? 'function' : JSON.parse(JSON.stringify(v ?? null));
const observe = async path => {
  const m = await load(path), out = [];
  const receiver = {tag: 'r', m(...args) { m.record.push(['m', this === receiver, ...args]); return args.length; }};
  const run = (name, ...args) => {
    m.record.length = 0;
    let result;
    try { result = ['ok', describe(m[name](...args))]; } catch (e) { result = ['throw', e.constructor.name]; }
    out.push([name, result, describe(m.record)]);
  };
  for (const args of [[1], [1, undefined], [1, 'given'], [undefined], [null, null]]) run('encode', ...args);
  for (const args of [[receiver], [receiver, 0], [{}], [null]]) run('derived', ...args);
  for (const args of [[3], [3, 'x'], [undefined]]) run('plain', ...args);
  for (const args of [['k'], ['k', new Set(['z'])]]) run('constructed', ...args);
  for (const args of [[1], [1, 5], ['s']]) run('arithmetic', ...args);
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: original.length}));
