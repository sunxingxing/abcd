// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = async path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
// Explicit body initialization models the observable behavior independently
// of native default-parameter syntax and the compiler's captured-cell prologue.
const model = {
  bind(a, b, c, ...provided) {
    let predicate = provided[0];
    if (predicate === undefined) predicate = function() { return false; };
    return function(mode, replacement) {
      if (mode === 'read') return predicate;
      if (mode === 'write') { predicate = replacement; return predicate; }
      return predicate(a, b, c);
    };
  },
  captureFactory(value) {
    return function(...provided) {
      let callback = provided[0];
      if (callback === undefined) callback = function() { return value; };
      return function(mode, replacement) {
        if (mode === 'write') { value = replacement; return callback(); }
        return mode ? callback() : callback;
      };
    };
  }
};
function observe(api) {
  const rows = [[api.bind.length]];
  for (const kind of ['missing', 'undefined', 'null', 'false', 'zero', 'callback', 'throwing'])
  for (const values of [[1, 2, 3], [undefined, null, false], [{}, [], 'text']]) {
    const trace = [], fault = {};
    const supplied = kind === 'callback' || kind === 'throwing' ? function(...args) {
      trace.push([this === undefined, args.length, ...args.map((value, i) => value === values[i])]);
      if (kind === 'throwing') throw fault;
      return 17;
    } : ({undefined, null: null, false: false, zero: 0})[kind];
    const make = () => kind === 'missing' ? api.bind(...values) : api.bind(...values, supplied);
    const first = make(), second = make();
    const read = first('read');
    rows.push([kind, typeof read, typeof read === 'function' ? read.length : read,
      read === first('read'), read === second('read'), read === supplied]);
    let result;
    try { result = ['return', first('run')]; }
    catch (error) { result = ['throw', error === fault ? 'fault' : error.name]; }
    rows.push([trace, result]);
    const replacement = () => 23;
    const written = first('write', replacement), updated = first('read');
    let later;
    try { later = ['return', first('run')]; }
    catch (error) { later = ['throw', error === fault ? 'fault' : error.name]; }
    rows.push([written === replacement, updated === replacement, later, second('read') === read]);
  }
  for (const value of [undefined, null, false, 0, 'value', {}]) {
    const factory = api.captureFactory(value), isolated = api.captureFactory(value);
    const first = factory(), second = factory(undefined), third = isolated();
    const replacement = {};
    rows.push([factory.length, first(true) === value, first(false) === first(false),
      first(false) !== second(false), first(false).length]);
    rows.push([first('write', replacement) === replacement, second(true) === replacement,
      third(true) === value]);
  }
  return rows;
}
const expected = observe(model);
assert.deepEqual(observe(original), expected);
if (candidate) assert.deepEqual(observe(candidate), expected);
const shared = () => false;
const mutants = [
  {...model, bind(a,b,c,...provided) { return model.bind(a,b,c,provided[0] == null ? undefined : provided[0]); }},
  {...model, bind(a,b,c,...provided) { return model.bind(a,b,c,provided[0] === undefined ? shared : provided[0]); }},
  {...model, bind(a,b,c,...provided) { const dispatch = model.bind(a,b,c,...provided); const original = dispatch('read'); return (mode, replacement) => mode === 'write' ? replacement : mode === 'read' ? original : original(a,b,c); }},
  {...model, captureFactory(value) { const factory = model.captureFactory(value); return () => { const saved = factory(); return (mode, replacement) => mode === 'write' ? saved(true) : saved(mode, replacement); }; }},
];
for (const mutant of mutants) assert.notDeepEqual(observe(mutant), expected);
console.log(JSON.stringify({cases: expected.length, mutants: mutants.length, decompiled: !!candidate}));
