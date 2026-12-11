// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for awaits that end one arm of an if/else or switch,
// whose resume branch targets the join past the other arm. Records every
// settlement and call order.
const [originalPath, emittedPath] = process.argv.slice(2);
// Un-awaited callees in the other arm reject unobserved on both sides.
process.on('unhandledRejection', () => {});
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
// Settlement plus the number of microtask ticks it took: each await of the
// original is a resumption the emitted code must reproduce.
const settle = async run => {
  let ticks = 0, done = false;
  const count = () => { if (!done) { ++ticks; queueMicrotask(count); } };
  queueMicrotask(count);
  let result;
  try { result = ['ok', await run()]; } catch (e) { result = ['throw', e?.message ?? e]; }
  done = true;
  return [...result, ticks];
};
const observe = async path => {
  const m = await load(path), out = [], log = [];
  const waits = [() => async x => (log.push(['a', x]), 'r'), () => x => { log.push(['s', x]); },
    () => async () => { throw new Error('w'); }, () => () => { throw new Error('t'); }];
  for (const c of [true, false, 0, 'y'])
    for (const fa of waits) for (const fb of waits) {
      log.length = 0;
      out.push(['arms', await settle(() => m.arms(c, fa(), fb())), log.slice()]);
    }
  for (const k of [1, 2, 3, '1'])
    for (const fa of waits) {
      log.length = 0;
      out.push(['cases', await settle(() => m.cases(k, fa())), log.slice()]);
    }
  for (const c of [true, false]) for (const d of [true, 0]) for (const fa of waits) {
    log.length = 0;
    out.push(['nested', await settle(() => m.nested(c, d, fa())), log.slice()]);
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: original.length}));
