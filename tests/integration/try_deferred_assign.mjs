// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for deferred try assignments: the final value of the
// assigned variable on normal and every exceptional path.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const describe = v => typeof v === 'object' && v !== null ? (v.label ?? JSON.stringify(v)) : v;
const observe = async path => {
  const m = await load(path), out = [];
  const log = [];
  const once = () => { let n = 0; return x => { if (n++ === 0) throw new Error('once'); log.push(x?.message); return 9; }; };
  const gs = [() => s => s + '!', () => () => { throw new Error('g'); }, () => () => ({label: 'obj', valueOf() { throw new Error('v'); }}),
    () => () => ({label: 'num', valueOf() { return 4; }}), () => e => { log.push(e?.message); return 7; }, once];
  for (const s of ['{"a":1}', 'nope', '[2]']) out.push(['parse', describe(m.parse(s))]);
  for (const name of ['call', 'chain', 'both'])
    for (const make of gs) {
      log.length = 0; const g = make();
      let result; try { result = describe(m[name]('x', g)); } catch (e) { result = ['throw', e.message]; }
      out.push([name, result, log.slice()]);
    }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: original.length}));
