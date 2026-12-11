// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const [original, emitted] = process.argv.slice(2);
const load = file => import('data:text/javascript;base64,' + readFileSync(file).toString('base64'));
const expected = await load(original);
const actual = await load(emitted);
assert.deepEqual(Object.keys(actual), Object.keys(expected));

function trace(run, limit, pattern, failStep, failNote) {
  const log = [];
  const stepError = {kind: 'step error'};
  const noteError = {kind: 'note error'};
  const encode = value => value === stepError ? 'step error' : value === noteError ? 'note error' : value;
  let steps = 0;
  let notes = 0;
  const step = i => {
    log.push(['step', i]);
    if (steps++ === failStep) throw stepError;
    return pattern[(i + steps - 1) % pattern.length];
  };
  const note = value => {
    log.push(['note', encode(value)]);
    if (notes++ === failNote) throw noteError;
    return typeof value === 'number' ? value * 7 + 1 : value;
  };
  try {
    log.push(['return', encode(run(limit, step, note))]);
  } catch (error) {
    log.push(['throw', encode(error)]);
  }
  return log;
}

let cases = 0;
const patterns = [[0], [1], [2], [3], [4], [4, 4, 1], [4, 3, 2], [3, 4, 0]];
for (const name of Object.keys(expected)) {
  for (const limit of [0, 1, 2, 5]) for (const pattern of patterns) {
    for (const failStep of [-1, 0, 2]) for (const failNote of [-1, 0, 1]) {
      const input = [limit, pattern, failStep, failNote];
      assert.deepEqual(trace(actual[name], ...input), trace(expected[name], ...input), JSON.stringify([name, input]));
      ++cases;
    }
  }
}
console.log(JSON.stringify({cases}));
