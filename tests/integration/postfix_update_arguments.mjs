// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for postfix updates as member-call arguments: the old
// value reaches the call, the binding keeps the new value, and ToNumeric
// (valueOf), callee getters and the call itself happen in source order.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
let log = [];
const show = (key, v) => typeof v === 'bigint' ? `${v}n` : v;
const counter = () => ({valueOf() { log.push('valueOf'); return 4; }});
const observe = async path => {
  const mod = await load(path);
  const out = [];
  for (const fail of [false, true]) for (const make of [() => 1, () => '3', () => 2n, () => undefined, () => ({}), counter]) {
    const call = name => { log.push('get ' + name); return (...args) => { log.push(['call ' + name, args]); if (fail) throw new RangeError(name); return 'r'; }; };
    const receiver = {get m() { return call('m'); }, get k() { return call('k'); }};
    const a = new Proxy([], {get(t, key) { log.push(['get a', String(key)]); return key === 'length' ? 2 : 'a' + String(key); }});
    const text = {charCodeAt(k) { log.push(['charCodeAt', k]); if (fail) throw new RangeError('charCodeAt'); return 65 + k; }};
    const target = new Proxy({}, {set(t, key, v) { log.push(['set', key, v]); t[key] = v; return true; }});
    for (const name of ['increment', 'decrement', 'indexed', 'twice', 'sum', 'loop', 'copy', 'captured', 'capturedDown', 'counter', 'pack']) {
      log = [];
      let result;
      const args = name === 'indexed' ? [receiver, a, make()] : name === 'loop' || name === 'counter' ? [receiver, a] :
          name === 'copy' ? [target, text, make(), 1, 2] : name === 'pack' ? [receiver, text, target, 6] : [receiver, make()];
      try { result = ['value', await mod[name](...args)]; } catch (e) { result = ['throw', e.constructor.name, e instanceof RangeError ? e.message : '']; }
      out.push([name, fail, JSON.stringify(result, show), JSON.stringify(log, show)]);
    }
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
const first = original.findIndex((row, i) => JSON.stringify(row) !== JSON.stringify(emitted[i]));
assert.equal(first, -1, first < 0 ? '' : `${JSON.stringify(original[first])}\n${JSON.stringify(emitted[first])}`);
assert.equal(emitted.length, original.length);
console.log(JSON.stringify({cases: original.length}));
