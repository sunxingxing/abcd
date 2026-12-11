// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for nested for...of. Every iterator records acquisition,
// next, done/value reads and return; bodies, next, and return can throw.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const show = value => value instanceof Error ? `${value.name}:${value.message}` : value === undefined ? 'undefined' : value;
const iterable = (log, name, items, faults = {}) => ({
  [Symbol.iterator]() {
    log.push(`${name}:open`);
    if (faults.open) throw new RangeError(`${name}-open`);
    let i = 0;
    const iterator = {
      next() {
        log.push(`${name}:next${i}`);
        if (faults.next === i) throw new RangeError(`${name}-next`);
        if (faults.badResult === i) return 7;
        const done = i >= items.length;
        const value = items[i++];
        return { get done() { log.push(`${name}:done`); return done; }, get value() { log.push(`${name}:value`); return value; } };
      },
    };
    if (!faults.noReturn) iterator.return = () => {
      log.push(`${name}:return`);
      if (faults.returnThrows) throw new RangeError(`${name}-return`);
      return faults.returnValue === undefined ? {} : faults.returnValue;
    };
    return iterator;
  },
});
const faultSets = [{}, {open: true}, {next: 0}, {next: 1}, {badResult: 0}, {badResult: 1}, {noReturn: true}, {returnThrows: true}, {returnValue: 3}];
const observe = async path => {
  const mod = await load(path);
  const out = [];
  const run = (name, fn, log) => {
    let result;
    try { result = ['value', show(fn())]; } catch (error) { result = ['throw', show(error)]; }
    out.push([name, result, [...log]]);
  };
  const scenario = (name, build) => {
    for (const outerFault of faultSets) for (const innerFault of faultSets) for (const bodyAt of [-1, 0, 1, 2]) {
      const log = [];
      let calls = 0;
      const visit = (...args) => { log.push(`visit:${args.join(',')}`); if (calls++ === bodyAt) throw new TypeError('body'); };
      run(`${name} ${JSON.stringify([outerFault, innerFault, bodyAt])}`, () => build(log, outerFault, innerFault, visit), log);
    }
  };
  const inner = (log, id, items, fault) => iterable(log, `inner${id}`, items, fault);
  scenario('pairs', (log, o, i, v) => mod.pairs(iterable(log, 'outer', [{id: 1, ys: inner(log, 1, [10, 11], i)}, {id: 2, ys: inner(log, 2, [20], i)}], o), v));
  scenario('statementsAround', (log, o, i, v) => mod.statementsAround(iterable(log, 'outer', [{id: 1, ys: inner(log, 1, [10, 11], i)}, {id: 2, ys: inner(log, 2, [], i)}], o), v));
  scenario('innerOfOuterValue', (log, o, i, v) => mod.innerOfOuterValue(iterable(log, 'outer', [{ys: inner(log, 1, [1, 2], i)}], o), v));
  scenario('sequential', (log, o, i, v) => mod.sequential(iterable(log, 'outer', [{ys: inner(log, 1, [1], i), zs: inner(log, 2, [2], i)}], o), v));
  scenario('closures', (log, o, i, v) => mod.closures(iterable(log, 'outer', [{ys: inner(log, 1, [1, 2], i)}, {ys: inner(log, 2, [3], i)}], o), v));
  scenario('continued', (log, o, i, v) => mod.continued(iterable(log, 'outer', [{ys: inner(log, 1, [1, 2, 3, 4], i)}], o), v));
  scenario('localInInner', (log, o, i, v) => mod.localInInner(iterable(log, 'outer', [{ys: inner(log, 1, [1, 2], i)}], o), v));
  scenario('threeDeep', (log, o, i, v) => mod.threeDeep(iterable(log, 'outer', [{ys: iterable(log, 'mid', [{zs: inner(log, 1, [1, 2], i)}], o)}], {}), v));
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.equal(emitted.length, original.length);
for (let i = 0; i < original.length; ++i) assert.deepEqual(emitted[i], original[i], JSON.stringify(original[i]));
console.log(JSON.stringify({cases: original.length}));
