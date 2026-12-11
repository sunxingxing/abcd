// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for update expressions used as call arguments whose
// result is also used later (`s.charCodeAt(++i) + i`): the method read, the
// operand's numeric coercion and the call must keep their order.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const describe = v => typeof v === 'bigint' ? `${v}n` : v;
const observe = async path => {
  const m = await load(path), out = [], log = [];
  const run = (name, f) => {
    log.length = 0; let result;
    // Engine TypeError text quotes the source spelling; compare its class.
    try { result = describe(f()); } catch (e) { result = ['throw', e instanceof TypeError ? e.constructor.name : e.message]; }
    out.push([name, result, log.slice()]);
  };
  const traced = text => ({
    get charCodeAt() { log.push('get'); return k => (log.push(['call', describe(k)]), text.charCodeAt(Number(k))); },
    get length() { log.push('length'); return text.length; },
  });
  const counted = v => ({valueOf() { log.push(['valueOf', v]); return v; }});
  const hostile = {valueOf() { throw new Error('coerce'); }};
  const missing = {get charCodeAt() { log.push('get'); return undefined; }};
  for (const i of [0, 1, '2', 2n, counted(3), hostile, undefined])
    for (const s of [traced('a\\bc'), missing]) {
      run('pair', () => m.pair(s, i));
    }
  for (const s of ['plain', 'a\\b\\c', '\\', traced('x\\y')]) run('scan', () => m.scan(s));
  const o = {f(a, b) { log.push(['f', describe(a), describe(b)]); return 10; }};
  const keyedObject = {get m() { log.push('get m'); return x => (log.push(['m', describe(x)]), 100); }};
  for (const [a, b] of [[1, 2], ['3', 4n], [counted(5), counted(6)], [1, hostile], [hostile, 1]]) {
    run('both', () => m.both(o, a, b));
    run('keyed', () => m.keyed(keyedObject, 'm', a));
    run('keyed-missing', () => m.keyed(keyedObject, 'none', a));
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: original.length}));
