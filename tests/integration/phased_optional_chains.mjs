// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for two-link optional chains as member-call arguments
// in async functions and try blocks. Every link read is logged.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
let log = [];
const TAG = Symbol('name');
const show = (key, v) => v && typeof v === 'object' && TAG in v ? `<${v[TAG]}>` : v;
const node = (name, depth) => depth === 0 ? name : ({
  [TAG]: name,
  get b() { log.push([name, 'b']); return depth === 1 ? null : node(name + '.b', depth - 1); },
  get c() { log.push([name, 'c']); return depth === 1 ? null : node(name + '.c', depth - 1); },
  get d() { log.push([name, 'd']); return name + '.d'; },
});
const observe = async path => {
  const mod = await load(path);
  const out = [];
  log = [];
  for (const fail of [false, true]) for (const a of [null, undefined, 0, node('a', 1), node('a', 2), node('a', 3)]) {
    const receiver = {get m() { log.push('get m'); return (...args) => { log.push(['call m', args]); if (fail) throw new RangeError('m'); return 'r'; }; }};
    for (const name of ['chain', 'member', 'guarded']) {
      let result;
      try { result = ['value', await mod[name](receiver, a)]; } catch (e) { result = ['throw', e.constructor.name, e instanceof RangeError ? e.message : '']; }
      out.push([name, fail, JSON.stringify(a, show), JSON.stringify(result, show), JSON.stringify(log.splice(0), show)]);
    }
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
const first = original.findIndex((row, i) => JSON.stringify(row) !== JSON.stringify(emitted[i]));
assert.equal(first, -1, first < 0 ? '' : `${JSON.stringify(original[first])}\n${JSON.stringify(emitted[first])}`);
assert.equal(emitted.length, original.length);
console.log(JSON.stringify({cases: original.length}));
