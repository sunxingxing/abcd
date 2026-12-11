// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for `??` nested in the tested operand of another `??` as
// a member-call argument: receiver preserved, callee read before arguments,
// getter order and count, and null/undefined/falsy operands at every level.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const mod = await load(path), out = [], log = [];
  const proxy = (name, target) => new Proxy(target, {get(t, k) { if (typeof k === 'string') log.push(`${name}.${k}`); return t[k]; }});
  const sink = () => proxy('m', {tag: 'sink', set(...a) { log.push(['call', this?.tag, ...a]); return a.length; }});
  const run = (label, f) => {
    log.length = 0; let result;
    try { result = f(); } catch (e) { result = ['throw', e.constructor.name]; }
    out.push([label, JSON.stringify(result ?? null), JSON.stringify(log)]);
  };
  const values = [undefined, null, 0, '', 'a', 'b', false];
  const table = () => proxy('o', {'': 'empty', a: 0, b: null, c: undefined, false: 'no', 0: 'zero', undefined: 'U', null: 'N'});
  for (const c of values) {
    run('key', () => mod.key(sink(), table(), proxy('c', {type: c})));
    run('sole', () => mod.sole(sink(), table(), c));
    run('chained', () => mod.chained(sink(), table(), c === undefined || c === null ? c : proxy('c', {k: c})));
    for (const x of [undefined, null, 0]) run('sibling', () => mod.sibling(sink(), x, table(), c));
    run('deep', () => mod.deep(sink(), table(), proxy('p', {a: 'b', b: null, 0: 0, '': undefined, false: ''}), c));
    run('method', () => new mod.Holder(sink()).put(table(), c));
  }
  run('bad-table', () => mod.sole(sink(), null, 'a'));
  run('bad-callee', () => mod.sole({}, table(), 'a'));
  run('throwing-key', () => mod.key(sink(), table(), {get type() { log.push('boom'); throw new TypeError('k'); }}));
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
