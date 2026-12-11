// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for member calls whose earlier argument reads a
// TDZ-checked binding before a selection: getter and argument order, receiver
// binding, throwing getters, and module-level calls.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const trace = [];
const recorder = name => ({
  get p() {
    trace.push(`get ${name}.p`);
    const self = this;
    return function (...args) { trace.push(['call', this === self, args]); return args.length; };
  },
});
const box = name => ({
  get q() { trace.push(`get ${name}.q`); return `q:${name}`; },
  get r() { trace.push(`get ${name}.r`); return `r:${name}`; },
});
const throwing = () => ({ get q() { trace.push('throwing q'); throw new RangeError('q'); } });
const show = value => value instanceof Error ? value.name : value === undefined ? 'undefined' : JSON.parse(JSON.stringify(value));
const observe = async path => {
  const mod = await load(path);
  const out = [['module', mod.take(), show(mod.moduleResults)]];
  const record = async (name, run) => {
    trace.length = 0;
    let result;
    try { result = ['value', show(await run())]; }
    catch (error) { result = ['throw', show(error)]; }
    out.push([name, result, [...trace], mod.take()]);
  };
  const fns = {
    0: () => 0,
    no: x => { trace.push(['a', x]); return 0; },
    yes: x => { trace.push(['a', x]); return 'kept'; },
  };
  for (const a of [true, false, 0, 'x', null, undefined]) {
    await record(`ternary ${a}`, () => mod.ternary(recorder('o'), box('T'), a));
    await record(`nullish ${a}`, () => mod.nullish(recorder('o'), box('T'), a, 'fallback'));
    await record(`later ${a}`, () => mod.later(recorder('o'), box('T'), a));
    await record(`moduleCall ${a}`, () => mod.moduleCall(recorder('o'), a));
    await record(`ternary throwing ${a}`, () => mod.ternary(recorder('o'), throwing(), a));
    await record(`later throwing ${a}`, () => mod.later(recorder('o'), throwing(), a));
    await record(`ternary null ${a}`, () => mod.ternary(recorder('o'), null, a));
  }
  for (const [name, a] of Object.entries({no: fns.no, yes: fns.yes})) {
    await record(`either ${name}`, () => mod.either(recorder('o'), box('T'), a, 'b'));
    await record(`decorated ${name}`, () => mod.decorated(recorder('o'), box('T'), a, 'd'));
    await record(`either throwing ${name}`, () => mod.either(recorder('o'), throwing(), a, 'b'));
    await record(`decorated throwing ${name}`, () => mod.decorated(recorder('o'), throwing(), a, 'd'));
  }
  await record('either callee throws', () => mod.either(recorder('o'), box('T'), () => { throw new TypeError('x'); }, 'b'));
  await record('no callable', () => mod.ternary({}, box('T'), true));
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.equal(emitted.length, original.length);
for (let i = 0; i < original.length; ++i) assert.deepEqual(emitted[i], original[i], JSON.stringify(original[i]));
console.log(JSON.stringify({cases: original.length}));
