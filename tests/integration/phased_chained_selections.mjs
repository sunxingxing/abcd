// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for selection chains as member-call arguments: the value
// passed, how many getters run and in what order, receiver binding, throws.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const trace = [];
const receiver = () => {
  const self = {
    get m() { trace.push('get m'); return function (...args) { trace.push(['m', this === self, args]); return {n(x) { trace.push(['n', x]); return 'chained'; }}; }; },
  };
  return self;
};
const source = (values, throwing) => new Proxy({}, {get(_, key) {
  if (typeof key !== 'string') return undefined;
  trace.push(`get ${key}`);
  if (throwing === key) throw new RangeError(key);
  if (key === 'f' || key === 'g') return () => { trace.push(`call ${key}`); return values[key]; };
  return values[key];
}});
const pick = [0, 1, '', 'x', null, undefined];
const keys = ['b', 'c', 'd', 'e', 'f', 'g'];
const observe = async path => {
  const mod = await load(path);
  const out = [];
  const run = async (name, args) => {
    trace.length = 0;
    let result;
    try { result = ['value', await mod[name](...args)]; } catch (error) { result = ['throw', error.name]; }
    out.push([name, result instanceof Object ? JSON.stringify(result) : result, [...trace]]);
  };
  const names = Object.keys(mod).filter(name => typeof mod[name] === 'function');
  for (const name of names) {
    for (let mask = 0; mask < 64; ++mask) {
      for (const shift of [0, 3]) {
        const values = {};
        keys.forEach((key, i) => { values[key] = pick[((mask >> i) & 1) * 3 + shift % 3 + ((mask >> ((i + 1) % 6)) & 1)]; });
        await run(name, [receiver(), source(values), 'c-value']);
      }
    }
    for (const key of keys) await run(name, [receiver(), source({b: 1, c: 1, d: 1, e: 1, f: 1, g: 1}, key), 'c-value']);
    for (const key of keys) await run(name, [receiver(), source({}, key), 'c-value']);
    if (name.includes('ptional')) { await run(name, [receiver(), null, 'c-value']); await run(name, [receiver(), undefined, 'c-value']); }
    await run(name, [{}, source({b: 1}), 'c-value']);
    await run(name, [null, source({b: 1}), 'c-value']);
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.equal(emitted.length, original.length);
for (let i = 0; i < original.length; ++i) assert.deepEqual(emitted[i], original[i], JSON.stringify(original[i]));
console.log(JSON.stringify({cases: original.length}));
