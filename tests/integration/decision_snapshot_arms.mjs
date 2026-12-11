// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for conditions with an already-available selection
// operand: outcome, which getters run and in what order, and getter throws.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const trace = [];
const obj = (name, value) => new Proxy({}, {get(_, key) {
  trace.push(`${name}.${String(key)}`);
  if (value === 'throw') throw new RangeError(name);
  return value;
}});
const values = [0, 1, '', 'x', null, undefined, false, true];
const objects = ['a', 'b', 'c', 'd'];
const argumentFor = (kind, name, value) => kind === 'object' ? obj(name, value) : value;
const observe = async path => {
  const mod = await load(path);
  const out = [];
  const run = async (name, args) => {
    trace.length = 0;
    let result;
    try { result = ['value', await mod[name](...args)]; }
    catch (error) { result = ['throw', error.name]; }
    out.push([name, result, [...trace]]);
  };
  const shapes = {
    andOr: ['value', 'value', 'value'], andOrMember: ['value', 'object', 'value'], memberAndOr: ['object', 'value', 'value'],
    andAnd: ['value', 'object', 'value'], orAnd: ['value', 'object', 'value'], nullishRight: ['object', 'object', 'value'],
    threeWay: ['object', 'object', 'object', 'value'], compared: ['value', 'value', 'value', 'value'],
    elseBranch: ['value', 'object', 'value'], assigned: ['value', 'object', 'value'],
    tryCondition: ['object', 'object', 'value'], asyncCondition: ['object', 'object', 'value'],
  };
  const pick = [0, 1, 'x', null, undefined];
  for (const [name, kinds] of Object.entries(shapes)) {
    const walk = async (index, args) => {
      if (index === kinds.length) { await run(name, args); return; }
      for (const value of pick) await walk(index + 1, [...args, argumentFor(kinds[index], objects[index], value)]);
    };
    await walk(0, []);
    for (let i = 0; i < kinds.length; ++i) if (kinds[i] === 'object') {
      await run(name, kinds.map((kind, k) => k === i ? obj(objects[k], 'throw') : argumentFor(kind, objects[k], 1)));
    }
  }
  for (const p of values) for (const q of values) for (const c of values) {
    const seen = [];
    trace.length = 0;
    const n = mod.loopCondition(obj('a', p), obj('b', q), c, i => seen.push(i));
    out.push(['loop', n, seen, [...trace]]);
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.equal(emitted.length, original.length);
for (let i = 0; i < original.length; ++i) assert.deepEqual(emitted[i], original[i], JSON.stringify(original[i]));
console.log(JSON.stringify({cases: original.length}));
