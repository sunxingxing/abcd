// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for member calls whose arguments read TDZ-checked
// bindings, as the operand of `throw` inside try and in async functions.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const mod = await load(path);
  const out = [];
  for (const fail of [false, true]) {
    const log = [];
    Object.defineProperty(globalThis, 'probe', {configurable: true, get() { log.push('get probe'); return '!'; }});
    const receiver = {get m() { log.push('get m'); return (...args) => { log.push(['call m', args]); if (fail) throw new RangeError('m'); return 'r'; }; }};
    for (const name of ['guarded', 'rejected', 'plain']) {
      let result;
      try { result = ['value', await mod[name](receiver)]; } catch (e) { result = ['throw', e instanceof Error ? e.constructor.name : e, e instanceof RangeError ? e.message : '']; }
      if (result[1] instanceof Error) result[1] = ['error', result[1].constructor.name, result[1].message];
      out.push([name, fail, JSON.stringify(result), JSON.stringify(log.splice(0))]);
    }
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
const first = original.findIndex((row, i) => JSON.stringify(row) !== JSON.stringify(emitted[i]));
assert.equal(first, -1, first < 0 ? '' : `${JSON.stringify(original[first])}\n${JSON.stringify(emitted[first])}`);
assert.equal(emitted.length, original.length);
console.log(JSON.stringify({cases: original.length}));
