// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, fixture] = process.argv.slice(2);
const expected = await import('data:text/javascript,' + encodeURIComponent(readFileSync(fixture, 'utf8')));
const directory = mkdtempSync(join(tmpdir(), 'abcd-composed-snapshots-'));

function trace(name, fn, choose, branchValue, failAt) {
  const events = [], marker = {};
  const event = (name, ...args) => {
    events.push([name, ...args]);
    if (failAt === name) throw marker;
  };
  const coercion = {[Symbol.toPrimitive]() { event('convert a'); return 'A'; }};
  const item = {
    get flag() { event('flag', this === item); return choose; },
    get a() {
      event('a', this === item);
      return coercion;
    },
    get b() { event('b', this === item); return branchValue; },
    get c() { event('c', this === item); return 'C'; },
    get d() { event('d', this === item); return 'D'; },
  };
  let reads = 0;
  const record = {
    get item() { event('item', this === record, ++reads); return reads === 1 ? item : {}; },
  };
  const key = {[Symbol.toPrimitive]() { event('key'); return 'item'; }};
  const action = name === 'argumentsOf' || name === 'arrayArgument' ? function (...args) {
    event('invoke', this === undefined, ...args);
    return args;
  } : () => {
    event('invoke');
    return choose;
  };
  try {
    const value = fn(record, key, action);
    events.push(['return', Array.isArray(value) ? value.map(item => item === coercion ? 'coercion object' : item) : value]);
  } catch (error) {
    events.push(['throw', error === marker ? 'user error' : error.name]);
  }
  return events;
}

try {
  let compared = 0;
  for (const level of [0, 1, 2]) {
    const output = join(directory, `O${level}`), abc = output + '.abc';
    execFileSync(compiler, ['--extension=ts', '--module', '--merge-abc', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${abc}`, fixture]);
    execFileSync(engine, [abc, output, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const [record] = records.filter(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record));
    const actual = await import(pathToFileURL(join(output, record.source)));
    for (const name of Object.keys(expected)) {
      assert.equal(typeof actual[name], 'function');
      for (const choose of [false, true]) for (const value of [null, undefined, 0, 'B']) {
        for (const failAt of [undefined, 'key', 'item', 'flag', 'a', 'convert a', 'b', 'c', 'd', 'invoke']) {
          assert.deepEqual(trace(name, actual[name], choose, value, failAt), trace(name, expected[name], choose, value, failAt),
            `O${level}/${name}/${choose}/${value}/${failAt}`);
          ++compared;
        }
      }
    }
  }
  console.log(`${compared} composed snapshot trace comparisons`);
} finally { rmSync(directory, {recursive: true, force: true}); }
