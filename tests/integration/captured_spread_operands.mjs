// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle: which binding value is spread, iterator protocol order
// relative to sibling evaluations, and non-iterable or throwing spreads.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const trace = [];
const iter = (name, items, fault) => ({
  items: iter2(name + '.items', items),
  [Symbol.iterator]() {
    trace.push(`${name}:open`);
    if (fault === 'open') throw new RangeError('open');
    let i = 0;
    return { next() { trace.push(`${name}:next`); if (fault === i) throw new RangeError('next'); return i < items.length ? {done: false, value: items[i++]} : {done: true}; } };
  },
});
function iter2(name, items) {
  return { [Symbol.iterator]() { trace.push(`${name}:open`); let i = 0; return { next() { trace.push(`${name}:next`); return i < items.length ? {done: false, value: items[i++]} : {done: true}; } }; } };
}
const f = x => { trace.push(`f${x}`); return x * 10; };
const recorder = () => { const self = { get m() { trace.push('get m'); return function (...args) { trace.push(['this', this === self]); return args; }; } }; return self; };
const values = () => [iter('A', [1, 2]), iter('B', []), iter('C', [7], 'open'), iter('D', [7], 0), iter('E', [7, 8], 1), [5, 6], 'xy', null, undefined, 4];
const observe = async path => {
  const mod = await load(path);
  const out = [];
  const run = async (name, fn) => {
    trace.length = 0;
    let result;
    try { result = ['value', JSON.stringify(await fn())]; } catch (error) { result = ['throw', error.constructor.name]; }
    out.push([name, result, JSON.stringify(trace)]);
  };
  const changes = [() => () => {}, () => set => set(iter('Z', [3])), () => set => set([8]), () => set => set(null)];
  for (let v = 0; v < values().length; ++v) for (let c = 0; c < changes.length; ++c) {
    await run(`arraySpread ${v} ${c}`, () => mod.arraySpread(values()[v], changes[c]()));
    await run(`middleSpread ${v} ${c}`, () => mod.middleSpread(values()[v], changes[c](), f));
    await run(`twoSpreads ${v} ${c}`, () => mod.twoSpreads(values()[v], changes[c]()));
    await run(`callSpread ${v} ${c}`, () => mod.callSpread(recorder(), values()[v], changes[c]()));
    await run(`argsAround ${v} ${c}`, () => mod.argsAround(recorder(), values()[v], changes[c](), f));
    await run(`memberOfBinding ${v} ${c}`, () => mod.memberOfBinding(recorder(), values()[v], changes[c]()));
    await run(`plainCall ${v} ${c}`, () => mod.plainCall((...args) => { trace.push('g'); return args; }, values()[v], changes[c]()));
  }
  for (let v = 0; v < values().length; ++v) for (let w = 0; w < values().length; ++w)
    await run(`reassignedInBetween ${v} ${w}`, () => mod.reassignedInBetween(values()[v], values()[w], set => { trace.push('call'); set(); return 1; }));
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.equal(emitted.length, original.length);
for (let i = 0; i < original.length; ++i) assert.deepEqual(emitted[i], original[i], JSON.stringify(original[i]));
console.log(JSON.stringify({cases: original.length}));
