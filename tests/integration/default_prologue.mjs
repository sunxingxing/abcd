// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for expression parameter defaults in methods whose
// closures capture `this` (an environment prologue precedes the default
// tests): defaults reading an import, the class binding and an earlier
// default; supplied/undefined/null arguments; getter order and errors.
// The import of ./conf.js is replaced by one traced stub in both programs.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => {
  const text = readFileSync(path, 'utf8').replace(/import \{ conf \} from ["']\.\/conf\.js["'];/, 'const conf = globalThis.__conf;');
  assert.ok(text.includes('globalThis.__conf'));
  return import('data:text/javascript;base64,' + Buffer.from(`${text}\n// ${++fresh}`).toString('base64'));
};
const observe = async path => {
  const log = [];
  globalThis.__conf = {get size() { log.push('size'); return 4; }, get step() { log.push('step'); return 2; }};
  const m = await load(path), out = [];
  const run = (label, f) => {
    log.length = 0; let result;
    try { result = f(); } catch (e) { result = ['throw', e.constructor.name]; }
    out.push([label, result, log.slice()]);
  };
  const w = new m.Widget('abc');
  for (const args of [[], [undefined], [null], [5], [0, undefined], [1, 9], [undefined, 7], ['s'], ['s', undefined]]) {
    run('size', () => w.size(...args));
    run('offset', () => w.offset(...args));
    run('literal', () => w.literal(...args));
  }
  run('lengths', () => [w.size.length, w.offset.length, w.literal.length]);
  run('bad-this', () => m.Widget.prototype.size.call({tag: null}));
  run('base', () => { m.Widget.base = 1; return w.offset(); });
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
