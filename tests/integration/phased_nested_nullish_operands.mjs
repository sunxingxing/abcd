// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle: `e?.stack ?? ""` as an operand of `+`, as a call
// argument in async functions and try blocks. Every read is logged.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
let log = [];
const error = (stack, fail) => ({get stack() { log.push('get stack'); if (fail) throw new RangeError('stack'); return stack; }});
const observe = async path => {
  const mod = await load(path);
  const out = [];
  for (const fail of [false, true]) for (const e of [null, undefined, error('s', false), error(null, false), error(undefined, false), error(0, false), error('s', true),
      {toString() { log.push('toString'); return 'o'; }}]) {
    const value = e && typeof e === 'object' && !('stack' in e) ? {stack: e} : e;
    const log_ = {get e() { log.push('get e'); return (...args) => { log.push(['call e', args]); if (fail) throw new TypeError('e'); return 'r'; }; }};
    for (const name of ['right', 'left']) {
      log = [];
      let result;
      try { result = ['value', await mod[name](log_, value)]; } catch (q) { result = ['throw', q.constructor.name]; }
      out.push([name, fail, JSON.stringify(result), JSON.stringify(log)]);
    }
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
const first = original.findIndex((row, i) => JSON.stringify(row) !== JSON.stringify(emitted[i]));
assert.equal(first, -1, first < 0 ? '' : `${JSON.stringify(original[first])}\n${JSON.stringify(emitted[first])}`);
assert.equal(emitted.length, original.length);
console.log(JSON.stringify({cases: original.length}));
