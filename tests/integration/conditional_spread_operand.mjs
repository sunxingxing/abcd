// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = async path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
// Independent iterator protocol model; no conditional/spread literal lowering.
function collect(input, output = []) {
  const method = input[Symbol.iterator];
  const iterator = Reflect.apply(method, input, []);
  if (Object(iterator) !== iterator) throw new TypeError();
  const next = iterator.next;
  for (;;) {
    const item = Reflect.apply(next, iterator, []);
    if (Object(item) !== item) throw new TypeError();
    if (item.done) return output;
    output.push(item.value);
  }
}
const model = {
  optional(value) { return value === undefined ? [] : collect(value); },
  chosen(flag, left, right, tail) {
    let source;
    if (flag) source = left(); else source = right();
    const result = collect(source, [0]);
    result.push(tail());
    return result;
  }
};
function observe(api) {
  const rows = [];
  for (const mode of ['optional', 'chosen'])
  for (const flag of mode === 'optional' ? [undefined] : [false, true, 0, '', null, undefined, {}])
  for (const kind of ['undefined', 'null', 'number', 'array', 'string', 'iterator'])
  for (let fail = 0; fail < 11; ++fail) {
    const trace = [], fault = {};
    let calls = 0;
    const mark = name => { trace.push(name); if (++calls === fail) throw fault; };
    function input() {
      if (kind === 'undefined') return undefined;
      if (kind === 'null') return null;
      if (kind === 'number') return 7;
      if (kind === 'array') return [1, , 3];
      if (kind === 'string') return 'A\u{1f600}';
      const source = {get [Symbol.iterator]() {
        mark('iterator-get');
        return function() {
          mark(this === source ? 'iterator-call' : 'bad-source-this');
          let index = 0;
          const iterator = {get next() {
            mark('next-get');
            return function() {
              mark(this === iterator ? 'next-call' : 'bad-iterator-this');
              const n = index++;
              return {get done() { mark('done'); return n === 2; },
                get value() { mark('value'); return n; }};
            };
          }, return() { mark('close'); return {}; }};
          return iterator;
        };
      }};
      return source;
    }
    let result;
    try {
      const value = mode === 'optional' ? api.optional(input()) : api.chosen(flag,
        () => { mark('left'); return input(); },
        () => { mark('right'); return input(); },
        () => { mark('tail'); return 9; });
      result = ['return', value, Object.keys(value)];
    } catch (error) { result = ['throw', error === fault ? 'fault' : error.name]; }
    rows.push([trace, result]);
  }
  return rows;
}
const expected = observe(model);
assert.deepEqual(observe(original), expected);
if (candidate) assert.deepEqual(observe(candidate), expected);
const mutants = [
  {...model, optional(value) { return value == null ? [] : collect(value); }},
  {...model, chosen(flag, left, right, tail) { return model.chosen(!flag, left, right, tail); }},
  {...model, chosen(flag, left, right, tail) { const a = left(), b = right(); return model.chosen(flag, () => a, () => b, tail); }},
  {...model, chosen(flag, left, right, tail) { const last = tail(); return model.chosen(flag, left, right, () => last); }},
  // Reading the merged value before its defining selection models an invalid
  // array-allocation placement, even if the later branch itself is retained.
  {...model, optional(value) { let selected; const result = [...selected]; selected = value === undefined ? [] : value; return result; }},
  {...model, chosen(flag, left, right, tail) { let selected; const result = [0, ...selected, tail()]; selected = flag ? left() : right(); return result; }}
];
for (const mutant of mutants) assert.notDeepEqual(observe(mutant), expected);
console.log(JSON.stringify({cases: expected.length, mutants: mutants.length, decompiled: !!candidate}));
