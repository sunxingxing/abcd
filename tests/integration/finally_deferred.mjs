// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for try/catch/finally whose protected assignments are
// committed by moves after the try range (one exit continuation per try):
// assigned results, catch and finally effects, a nested try in finally,
// and exceptions escaping from the catch arm or the finally body.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const m = await load(path), out = [], log = [];
  const run = (label, f) => {
    log.length = 0; let result;
    try { result = f(); } catch (e) { result = ['throw', e.message]; }
    out.push([label, result, log.slice()]);
  };
  const act = (name, value) => (...args) => { log.push([name, ...args.map(a => a instanceof Error ? a.message : a)]); if (value === 'throw') throw new Error(name); return value; };
  for (const a of [5, 0, -2, 'throw']) for (const b of [0, 'throw']) for (const c of [0, 'throw'])
    run('guarded', () => m.guarded(act('a', a), act('b', b), act('c', c)));
  for (const mode of ['ok', 'null', 'throw-get', 'throw-call'])
    run('cert', () => m.cert({getInstance() { log.push('inst'); if (mode === 'throw-get') throw new Error('g');
      return {manager(id) { log.push(['mgr', id]); if (mode === 'throw-call') throw new Error('m'); return mode === 'null' ? null : {id}; }}; }}, 7));
  for (const fd of [3, -1, 0, 'throw']) for (const l of [0, 'throw-close', 'throw-open'])
    run('closing', () => m.closing(act('open', fd), x => { log.push(x); if (l === 'throw-close' && x.startsWith('close')) throw new Error('lc'); if (l === 'throw-open' && x.startsWith('open')) throw new Error('lo'); }));
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
