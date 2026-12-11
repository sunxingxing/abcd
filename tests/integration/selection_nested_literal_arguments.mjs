// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for selections inside nested array literals passed
// through a constructor or plain call to a member call.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
let log = [];
Object.defineProperty(globalThis, 'wrap', {configurable: true, get() { log.push('get wrap'); return v => { log.push(['wrap', v]); return v; }; }});
const show = (key, v) => v instanceof Map ? ['Map', [...v.entries()]] : v;
const observe = async path => {
  const mod = await load(path);
  const out = [];
  for (const fail of [false, true]) for (const a of [0, 1, null, 'x']) for (const b of [null, undefined, 0, 'y']) {
    const receiver = {
      get m() { log.push('get m'); return (...args) => { log.push(['call m', args]); if (fail) throw new Error('m'); return 'r'; }; },
      get merge() { log.push('get merge'); return (...args) => { log.push(['call merge', args]); return 'g'; }; },
    };
    const v = {get ext() { log.push('get ext'); return () => { log.push('call ext'); return 'e'; }; }};
    const item = {get id() { log.push('get id'); return b; }};
    for (const [name, args] of [['mapped', [receiver, a]], ['wrapped', [receiver, a, b]], ['merged', [receiver, v, item]]]) {
      let result;
      try { result = ['value', mod[name](...args)]; } catch (e) { result = ['throw', e.message]; }
      out.push([name, fail, a, b, JSON.stringify(result, show), JSON.stringify(log.splice(0), show)]);
    }
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
const first = original.findIndex((row, i) => JSON.stringify(row) !== JSON.stringify(emitted[i]));
assert.equal(first, -1, first < 0 ? '' : `${JSON.stringify(original[first])}\n${JSON.stringify(emitted[first])}`);
assert.equal(emitted.length, original.length);
console.log(JSON.stringify({cases: original.length}));
