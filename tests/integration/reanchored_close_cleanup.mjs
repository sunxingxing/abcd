// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {pathToFileURL} from 'node:url';

const {run} = await import(pathToFileURL(process.argv[2]));

async function observe(fault) {
  const events = [];
  const issue = {};
  let failed = false;
  const action = (name, result) => (...args) => {
    events.push([name, ...args.map(value => value === issue ? 'issue' : value)]);
    if (name === fault && !failed) {
      failed = true;
      throw issue;
    }
    return result;
  };
  const iterator = {next: action('next', {value: 1, done: false}), return: action('return', {done: true})};
  const actions = {
    initial: 0, test: action('test', true), value: action('value', 42),
    other: action('other', false), step: action('step'), cleanup: action('cleanup', 6),
    consume: action('consume'), exhausted: action('exhausted', 8),
    catch: action('catch', -1), done: action('done', 77),
  };
  return [fault, await run({[Symbol.iterator]: () => iterator}, actions), events];
}

// These traces come from executing both pinned API18 ABCs in Ark. A cleanup
// failure during inline return cleanup enters another cleanup before the outer
// catch. Success, value failure and close failure each run cleanup only once.
const prefix = [['next'], ['test', 1], ['value', 1], ['return']];
const clean = ['cleanup', 0], consume = ['consume', 6], caught = ['catch', 'issue', 6];
const expected = [
  ['none', 42, [...prefix, clean, consume]],
  ['cleanup', -1, [...prefix, clean, clean, consume, caught]],
  ['consume', -1, [...prefix, clean, consume, ['cleanup', 6], consume, caught]],
  ['value', -1, [...prefix, clean, consume, caught]],
  ['return', -1, [...prefix, clean, consume, caught]],
];
const actual = [];
for (const [fault] of expected) actual.push(await observe(fault));
assert.deepEqual(actual, expected);
