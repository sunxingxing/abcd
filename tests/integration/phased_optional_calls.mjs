// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for optional member calls `o.cb?.(v)` in async functions
// and try blocks. Member reads, the receiver of each call, argument reads and
// injected throws are logged in order.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
let log = [];
Object.defineProperty(globalThis, 'g', {configurable: true, get() { log.push('get g'); return v => { log.push(['g', v]); return v; }; }});
const callee = (kind, fail) => kind === 0 ? null : kind === 1 ? undefined : kind === 2 ? 0 : function(...args) {
  log.push(['call', args, this && this.name]);
  if (fail) throw new RangeError('cb');
  return 'r';
};
const observe = async path => {
  const mod = await load(path);
  const out = [];
  for (let kind = 0; kind < 4; ++kind) for (const fail of [false, true]) for (const failRead of [false, true]) {
    const object = name => ({name, get cb() { log.push([name, 'get cb']); if (failRead) throw new Error('read'); return callee(kind, fail); },
        get key() { log.push([name, 'get key']); return callee(kind, fail); }, get p() { log.push([name, 'get p']); return object(name + '.p'); }});
    const p = {get x() { log.push('get x'); return 'x'; }};
    const run = async (name, ...args) => {
      let result;
      try { result = ['value', await mod[name](...args)]; }
      catch (e) { result = ['throw', e.constructor.name, e.constructor === Error || e.constructor === RangeError ? e.message : '']; }
      out.push([name, kind, fail, failRead, JSON.stringify(result), JSON.stringify(log)]);
      log = [];
    };
    await run('direct', object('o'), 1);
    await run('value', object('o'), 1, 2);
    await run('guarded', object('o'), 3);
    await run('computed', object('o'), 'key', 4);
    await run('argument', object('o'), p);
    await run('twice', object('o'), 5);
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
const first = original.findIndex((row, i) => JSON.stringify(row) !== JSON.stringify(emitted[i]));
assert.equal(first, -1, first < 0 ? '' : `${JSON.stringify(original[first])}\n${JSON.stringify(emitted[first])}`);
assert.equal(emitted.length, original.length);
console.log(JSON.stringify({cases: original.length}));
