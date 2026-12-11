// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';

// Only generated draft syntax crosses this boundary. The oracle stays outside
// engine inputs and tests normal-result saves, not Ark/device qualification.
const source = execFileSync(process.argv[2], ['--emit-results'], { encoding: 'utf8' });
const { functions } = await import(`data:text/javascript;base64,${Buffer.from(source).toString('base64')}`);
assert.equal(functions.length, 6); // Getter/call for three pinned profiles.

const oracle = (kind) => (initialize, first, second) => {
  let saved = initialize();
  try {
    saved = kind === 'getter' ? first.field : first();
    return kind === 'getter' ? second.field : second();
  } catch {
    return saved;
  }
};
const faults = [undefined, { fault: true }];
const oldValues = [undefined, null, 0, { old: true }, Symbol('old')];
const newValues = [undefined, 17, { next: true }];
const returned = { returned: true };
function run(fn, kind, spec) {
  const trace = [];
  const initialize = () => {
    trace.push('initialize');
    if (spec.initial) throw spec.fault;
    return spec.old;
  };
  const read = (name, throws, value, receiver) => {
    trace.push(`${name}:${receiver}`);
    if (throws) throw spec.fault;
    return value;
  };
  let first, second;
  if (kind === 'getter') {
    first = { get field() { return read('first', spec.first, spec.next, this === first); } };
    second = { get field() { return read('second', spec.second, returned, this === second); } };
  } else {
    first = function () { return read('first', spec.first, spec.next, this === undefined); };
    second = function () { return read('second', spec.second, returned, this === undefined); };
  }
  try { return { value: fn(initialize, first, second), thrown: false, trace }; }
  catch (value) { return { value, thrown: true, trace }; }
}
const same = (a, b) => Object.is(a.value, b.value) && a.thrown === b.thrown &&
  JSON.stringify(a.trace) === JSON.stringify(b.trace);
// These plausible wrong lowerings must be distinguished by the same cases.
const negatives = [
  (kind) => (initialize, first, second) => {
    const saved = initialize();
    try {
      const next = kind === 'getter' ? first.field : first();
      const value = kind === 'getter' ? second.field : second();
      void next;
      return value;
    } catch { return saved; } // Delayed normal save loses the new catch state.
  },
  (kind) => (initialize, first, second) => {
    let saved = initialize();
    try {
      saved = undefined; // Writing before successful completion loses old state.
      saved = kind === 'getter' ? first.field : first();
      return kind === 'getter' ? second.field : second();
    } catch { return saved; }
  },
  (kind) => (initialize, first, second) => {
    let saved;
    try { // The initializer's failure belongs outside the protected range.
      saved = initialize();
      saved = kind === 'getter' ? first.field : first();
      return kind === 'getter' ? second.field : second();
    } catch { return saved; }
  },
];
const detected = negatives.map(() => 0);
let cases = 0;
for (let i = 0; i < functions.length; ++i) {
  const kind = i % 2 ? 'call' : 'getter';
  for (const old of oldValues) for (const next of newValues) for (const fault of faults)
    for (const initial of [false, true]) for (const first of [false, true]) for (const second of [false, true]) {
      const spec = { old, next, fault, initial, first, second };
      const expected = run(oracle(kind), kind, spec);
      assert.ok(same(run(functions[i], kind, spec), expected), `profile ${Math.floor(i / 2)} ${kind} case ${cases}`);
      negatives.forEach((negative, n) => { detected[n] += !same(run(negative(kind), kind, spec), expected); });
      ++cases;
    }
}
assert.ok(detected.every((count) => count > 0));
console.log(JSON.stringify({ cases, negativeDetections: detected }));
