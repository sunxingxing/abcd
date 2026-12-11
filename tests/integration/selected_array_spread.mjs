// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = async path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
function model(value) {
  const result = [];
  if (value === undefined || value === null) return result;
  for (const item of value) result.push(item);
  return result;
}
function observe(fn) {
  const rows = [];
  for (let mode = 0; mode < 8; ++mode) for (let fail = 0; fail < 16; ++fail) {
    const trace = [], fault = {}, object = {};
    let steps = 0, index = 0;
    const event = name => { trace.push(name); if (++steps === fail) throw fault; };
    const iterable = {
      get [Symbol.iterator]() {
        event('iterator-get');
        return function() {
          event(this === iterable ? 'iterator-this' : 'iterator-wrong-this');
          const iterator = {
            get next() {
              event('next-get');
              return function() {
                event(this === iterator ? 'next-this' : 'next-wrong-this');
                const current = index++;
                return {
                  get done() { event('done'); return current === 2; },
                  get value() { event('value'); return current ? object : -0; }
                };
              };
            },
            get return() { event('return-get'); return () => { event('return-call'); return {}; }; }
          };
          return iterator;
        };
      }
    };
    const value = [undefined, null, false, 0, '', 'ab', [object, -0], iterable][mode];
    let result;
    try {
      const array = fn(value);
      result = ['ok', Array.isArray(array), array !== value,
        array.map(v => v === object ? 'object' : Object.is(v, -0) ? '-0' : v)];
    } catch (error) { result = ['throw', error === fault ? 'fault' : error.name]; }
    rows.push([trace, result]);
  }
  rows.push(fn(undefined) !== fn(undefined));
  return rows;
}
const expected = observe(model);
assert.deepEqual(observe(original.collect), expected);
if (candidate) assert.deepEqual(observe(candidate.collect), expected);
assert.notDeepEqual(observe(value => [...(value || [])]), expected);
assert.notDeepEqual(observe(value => value ?? []), expected);
assert.notDeepEqual(observe(value => Array.from(value ?? [])), expected);
console.log(JSON.stringify({cases: expected.length, mutants: 3, decompiled: !!candidate}));
