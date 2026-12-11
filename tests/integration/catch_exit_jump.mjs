// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for try/catch inside a for-of body (the catch's exit
// jump sits just past the enclosing iterator-close range): listener and value
// calls, caught errors, iterator next/return protocol and errors from next.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const m = await load(path), out = [], log = [];
  const iterable = (items, failAt = -1) => ({
    [Symbol.iterator]() {
      let i = 0;
      return {
        next() { log.push(`next ${i}`); if (i === failAt) throw new Error('next'); return i < items.length ? {done: false, value: items[i++]} : {done: true}; },
        return() { log.push('return'); return {}; }
      };
    }
  });
  const run = (label, f) => {
    log.length = 0; let result;
    try { result = f(); } catch (e) { result = ['throw', e.message]; }
    out.push([label, JSON.parse(JSON.stringify(result ?? null)), log.slice()]);
  };
  const listener = (id, fail) => ({on(ev) { log.push(`on ${id} ${ev}`); if (fail) throw new Error(`l${id}`); }});
  const item = (id, v) => ({id, value() { log.push(`value ${id}`); if (v === 'throw') throw new Error(`v${id}`); return v; }});
  for (const failAt of [-1, 0, 2]) {
    run('notify', () => m.notify(Object.assign(iterable([listener(1, false), listener(2, true), listener(3, false)], failAt), {length: 3}), 'ev', x => log.push(x)));
    run('sumSafe', () => m.sumSafe(iterable([item(1, 4), item(2, 'throw'), item(3, 5)], failAt), {total: 0, failed: 0}));
  }
  run('notify-array', () => m.notify([listener(1, true), listener(2, true)], 'x', x => log.push(x)));
  run('sumSafe-empty', () => m.sumSafe([], {total: 1, failed: 0}));
  run('notify-bad', () => m.notify({[Symbol.iterator]() { throw new Error('iter'); }}, 'x', x => log.push(x)));
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
