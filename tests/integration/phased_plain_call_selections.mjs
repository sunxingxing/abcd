// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for plain calls (global callees) holding a selection,
// as member-call arguments in async functions and try blocks. Callee reads
// (global getters), operand reads and calls are logged in order.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
let log = [];
const TAG = Symbol('name');
const show = (key, v) => v && typeof v === 'object' && TAG in v ? `<${v[TAG]}>` : typeof v === 'function' ? '<function>' : v;
let failWrap = false;
Object.defineProperty(globalThis, 'wrap', {configurable: true, get() {
  log.push('get wrap');
  return v => { log.push(['wrap', v]); if (failWrap) throw new RangeError('wrap'); return ['w', v]; };
}});
Object.defineProperty(globalThis, 'twice', {configurable: true, get() {
  log.push('get twice');
  return v => { log.push(['twice', v]); return [v, v]; };
}});
const sized = name => ({[TAG]: name, get size() { log.push([name, 'size']); return name; }});
const values = () => [null, undefined, 0, '', 'v', sized('s')];
const observe = async path => {
  const mod = await load(path);
  const out = [];
  for (const fail of [false, true]) for (const c of [true, false]) for (let i = 0; i < 6; ++i) for (let j = 0; j < 6; ++j) {
    failWrap = fail && (i + j) % 2 === 0;
    const receiver = {get m() { log.push('get m'); return (...args) => { log.push(['call m', args]); if (fail) throw new Error('call'); return 'r'; }; }};
    const run = async (name, ...args) => {
      let result;
      try { result = ['value', await mod[name](...args)]; }
      catch (e) { result = ['throw', e.constructor.name, e.constructor === Error || e.constructor === RangeError ? e.message : '']; }
      out.push([name, fail, c, i, j, JSON.stringify(result, show), JSON.stringify(log, show)]);
      log = [];
    };
    const p = () => { const [a, b] = [values()[i], values()[j]]; return {get a() { log.push('get a'); return a; }, get b() { log.push('get b'); return b; }}; };
    await run('direct', receiver, p());
    await run('optional', receiver, p());
    await run('conditional', receiver, c, p());
    await run('nested', receiver, p());
    await run('guarded', receiver, p());
    await run('awaited', receiver, p());
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
const first = original.findIndex((row, i) => JSON.stringify(row) !== JSON.stringify(emitted[i]));
assert.equal(first, -1, first < 0 ? '' : `${JSON.stringify(original[first])}\n${JSON.stringify(emitted[first])}`);
assert.equal(emitted.length, original.length);
console.log(JSON.stringify({cases: original.length}));
