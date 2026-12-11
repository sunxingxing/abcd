// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for `??` whose left operand is a selection or an
// optional chain, as member-call arguments in async functions.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
let log = [];
const TAG = Symbol('name');
const show = (key, v) => v && typeof v === 'object' && TAG in v ? `<${v[TAG]}>` : v;
const sized = name => ({[TAG]: name, get size() { log.push([name, 'size']); return name === 'empty' ? null : name === 'zero' ? 0 : name; }});
const values = () => [null, undefined, 0, '', 'v', sized('s'), sized('empty'), sized('zero')];
const observe = async path => {
  const mod = await load(path);
  const out = [];
  for (const fail of [false, true]) for (const c of [true, false]) for (let i = 0; i < 8; ++i) for (let j = 0; j < 8; ++j) {
    const receiver = {get m() { log.push('get m'); return (...args) => { log.push(['call m', args]); if (fail) throw new Error('call'); return 'r'; }; }};
    const p = () => { const [a, b] = [values()[i], values()[j]];
      return {get a() { log.push('get a'); return a; }, get b() { log.push('get b'); return b; }, get c() { log.push('get c'); return c; }}; };
    const run = async (name, ...args) => {
      let result;
      try { result = ['value', await mod[name](...args)]; } catch (e) { result = ['throw', e.constructor.name, e.constructor === Error ? e.message : '']; }
      out.push([name, fail, c, i, j, JSON.stringify(result, show), JSON.stringify(log, show)]);
      log = [];
    };
    await run('short', receiver, p());
    await run('optional', receiver, p());
    await run('wrapped', receiver, p());
    await run('literal', receiver, p());
    await run('parameter', receiver, p(), 'd');
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
const first = original.findIndex((row, i) => JSON.stringify(row) !== JSON.stringify(emitted[i]));
assert.equal(first, -1, first < 0 ? '' : `${JSON.stringify(original[first])}\n${JSON.stringify(emitted[first])}`);
assert.equal(emitted.length, original.length);
console.log(JSON.stringify({cases: original.length}));
