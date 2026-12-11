// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for awaits reached after a catch handler (the resume
// mode constant must survive the catch entry): resolved/rejected/thenable
// awaited values, synchronous throws before and inside the try, the catch
// logs, results, and the interleaving with other microtasks.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const outcome = (kind, value, log) => {
  if (kind === 'value') return value;
  if (kind === 'reject') return Promise.reject(new Error(value));
  if (kind === 'thenable') return {then(ok) { log.push('then'); ok(value); }};
  throw new Error(`sync ${value}`);
};
const observe = async path => {
  const m = await load(path), out = [];
  const settle = async (label, start) => {
    const log = [];
    let result;
    const p = start(log);
    Promise.resolve().then(() => log.push('tick1')).then(() => log.push('tick2')).then(() => log.push('tick3'));
    try { result = ['ok', await p]; } catch (e) { result = ['reject', e.message]; }
    out.push([label, result, log]);
  };
  const kinds = ['value', 'reject', 'thenable', 'sync'];
  for (const name of ['0.0.0.0/x', 'app']) for (const a of kinds) for (const after of ['value', 'reject'])
    await settle('restore', log => m.restore(
      {context: 'ctx', getTag: u => { log.push(['tag', u]); return u ? 'T' : 't'; },
       reportFail: u => log.push(['fail', u]), after: () => { log.push('after'); return outcome(after, 'late', log); }},
      {name, code: 7},
      {onRestore: c => { log.push(['up', c]); return outcome(a, 'up', log); }},
      {onRestore: c => { log.push(['clone', c]); return outcome(a, 'clone', log); }},
      (...args) => log.push(args)));
  for (const a of kinds) for (const b of kinds)
    await settle('twice', log => m.twice(() => outcome(a, 'a', log), () => outcome(b, 2, log), x => log.push(x)));
  await settle('restore-getter', log => m.restore({getTag: () => 'g'}, {get name() { throw new Error('name'); }}, null, null, null));
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
