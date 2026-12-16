// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [exporter, fixtures] = process.argv.slice(2);
const moduleFrom = path => import(`data:text/javascript;base64,${readFileSync(path).toString('base64')}`);
const expected = await moduleFrom(join(fixtures, 'argument_prefix_snapshot.js'));
const names = ['check', 'checkComputed', 'checkBarrier', 'checkLaterArgument'];
const failure = Symbol('injected failure');

function observe(fn, result, replace, failAt) {
  const events = [];
  const event = (...entry) => {
    events.push(entry);
    if (events.length === failAt) throw failure;
  };
  const target = {
    get check() {
      event('method');
      return function(...args) {
        event('invoke', this === target, ...args);
        return result;
      };
    },
  };
  let receiver = target;
  let counter = 0;
  const object = {
    get target() { event('receiver'); return receiver; },
    get key() { event('key'); return 'check'; },
    get counter() { event('read-counter'); return counter + 1; },
    set counter(value) {
      event('write-counter', value);
      counter = value;
      if (replace) receiver = {check() { event('replacement'); return 'a'; }};
    },
    get tail() { event('later-argument'); return 8; },
  };
  const next = () => { event('next'); return 5; };
  const barrier = () => event('barrier');
  try { return {value: fn(object, next, barrier), events}; }
  catch (error) { return {error, events}; }
}

// Hoisting the prefix ahead of the lookup changes both the selected function
// and its receiver. The replacement is observable even when both return 'a'.
const hoisted = (object, next) => {
  object.counter = next();
  const result = object.target.check(object.counter);
  return result === 'a' || result === 'b';
};
assert.notDeepEqual(observe(hoisted, 'a', true, 0), observe(expected.check, 'a', true, 0));

const temp = mkdtempSync(join(tmpdir(), 'abcd-argument-prefix-snapshot-'));
let comparisons = 0;
try {
  for (const opt of [0, 1, 2]) {
    const input = join(fixtures, `argument-prefix-snapshot-o${opt}.abc`);
    const output = join(temp, `o${opt}`);
    execFileSync(exporter, [input, output, '--debug-artifacts', '--workers', '8']);
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = manifest.records.find(row => row.planned_source === 'sources/argument_prefix_snapshot.mjs');
    assert.equal(record?.source_complete, true, JSON.stringify(record?.source_failure));
    const actual = await moduleFrom(join(output, record.source));
    for (const name of names) for (const result of ['a', 'b', 'other', undefined]) {
      for (const replace of [false, true]) {
        const normal = observe(expected[name], result, replace, 0);
        for (let failAt = 0; failAt <= normal.events.length; ++failAt) {
          const oracle = observe(expected[name], result, replace, failAt);
          if (failAt) assert.equal(oracle.error, failure);
          assert.deepEqual(observe(actual[name], result, replace, failAt), oracle);
          ++comparisons;
        }
      }
    }
  }
} finally {
  rmSync(temp, {recursive: true, force: true});
}
console.log(`${comparisons} argument prefix and snapshot comparisons passed`);
