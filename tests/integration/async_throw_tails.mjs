// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for async completion layouts: bodies whose protected
// range ends in a throw (no trailing resolve), and empty catches whose
// promise copy follows constant stores. Records every settlement and call.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const settle = async run => {
  try { return ['ok', await run()]; } catch (e) { return ['throw', e?.message ?? e]; }
};
const observe = async path => {
  const m = await load(path), out = [], log = [];
  const svcs = [null, undefined, {r: (...a) => (log.push(a), {invoked: true, result: a.join('|')})},
    {r: (...a) => (log.push(a), {invoked: false, result: 'no'})},
    {r: () => { throw new Error('r'); }}, {r: () => null}];
  for (const svc of svcs) { log.length = 0; out.push(['check', await settle(() => m.check(svc, 1, 'b')), log.slice()]); }
  for (const x of [5, 1, Promise.resolve(3), Promise.reject(new Error('rej')), 'z'])
    out.push(['rethrow', await settle(() => m.rethrow(x))]);
  const fns = [() => async v => (log.push(['f', v]), 2), () => () => { throw new Error('t'); },
    () => async () => { throw new Error('a'); }, () => v => (log.push(['g', v]), 0)];
  for (const fa of fns) for (const fb of fns) {
    log.length = 0;
    out.push(['swallow', await settle(() => m.swallow(fa(), fb(), 'c')), log.slice()]);
    log.length = 0;
    out.push(['recover', await settle(() => m.recover(fa(), fb())), log.slice()]);
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: original.length}));
