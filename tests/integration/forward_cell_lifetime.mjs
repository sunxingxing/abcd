// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
const load = path => import('data:text/javascript;base64,' + Buffer.from(readFileSync(path)).toString('base64'));
const oracle = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
function observe(run, flags, fail, secondFail) {
  const trace = [], output = [], faults = [{}, {}];
  const shared = {};
  let step = 0;
  const touch = (...values) => {
    trace.push(values);
    ++step;
    if (step === fail) throw faults[0];
    if (step === secondFail) throw faults[1];
  };
  const input = new Proxy(flags.map((active, rank) => {
    if (!active) return null;
    const row = { get forEach() {
      touch('forEach.get', rank);
      return function(callback) {
        assert.equal(this, row);
        touch('forEach.call', rank);
        callback(shared);
        touch('after first', rank);
        callback(rank);
        touch('after second', rank);
      };
    }};
    return row;
  }), { get(target, key) { touch('input', key); return target[key]; } });
  const log = { get push() {
    touch('push.get');
    return function(value) {
      assert.equal(this, log);
      touch('push.call', typeof value === 'function' ? 'closure' : value);
      output.push(value);
    };
  }};
  let outcome;
  let readCleanup;
  const expose = read => {
    readCleanup = read;
    touch('expose');
  };
  try { outcome = {returned: run(input, log, expose)}; }
  catch (error) {
    const index = faults.indexOf(error);
    if (index < 0) throw error;
    outcome = {fault: index};
  }
  const arrays = output.filter(value => typeof value === 'function').map(read => {
    const value = read();
    assert.equal(value, read());
    assert.equal(value[0], shared);
    return value;
  });
  assert.equal(new Set(arrays).size, arrays.length);
  return {trace, outcome, cleanups: readCleanup(), output: output.map(value => typeof value === 'function'
    ? Array.from(value(), item => item === shared ? 'shared' : item) : value)};
}
let cases = 0;
for (const flags of [[], [false], [true], [false, true], [true, false, true], [true, true, true]]) {
  const length = observe(oracle.run, flags, 0, 0).trace.length;
  for (let fail = 0; fail <= length; ++fail) {
    for (const second of [0, fail + 1, fail + 2]) {
      const expected = observe(oracle.run, flags, fail, second);
      if (candidate) assert.deepEqual(observe(candidate.run, flags, fail, second), expected, JSON.stringify({flags, fail, second}));
      ++cases;
    }
  }
}
console.log(JSON.stringify({cases, decompiled: !!candidate}));
