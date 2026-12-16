// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, fixture] = process.argv.slice(2);
for (const line of readFileSync(join(fixture, 'SHA256SUMS'), 'utf8').trim().split('\n')) {
  const [expected, file] = line.split(/\s+/);
  assert.equal(createHash('sha256').update(readFileSync(join(fixture, file))).digest('hex'), expected, file);
}
const original = readFileSync(join(fixture, 'optional_statement_head.js')).toString('base64');
const oracle = await import(`data:text/javascript;base64,${original}`);

function observe(fn, args, failAt) {
  const trace = [];
  const thrown = new RangeError('probe');
  const step = (name, value) => {
    trace.push([name, value]);
    if (name === failAt) throw thrown;
    return value;
  };
  try {
    return {value: fn(...args, step), trace};
  } catch (error) {
    return {thrown: error === thrown, error: error.constructor.name, trace};
  }
}

const temporary = mkdtempSync(join(tmpdir(), 'abcd-optional-statement-head-'));
try {
  for (const opt of [0, 1, 2]) {
    const output = join(temporary, `o${opt}`);
    execFileSync(engine, [join(fixture, `optional-statement-head-o${opt}.abc`), output,
      '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
    const record = records.find(item => item.planned_source?.endsWith('/optional_statement_head.mjs'));
    assert.ok(record?.source_complete && record.source, JSON.stringify(record?.source_failure));
    const sourcePath = join(output, record.source);
    const sourceText = readFileSync(sourcePath, 'utf8');
    // Value positions remain unparenthesized; only statement heads are grouped.
    assert.match(sourceText, /const \b[A-Za-z_]\w* = \{\n?\s*tag: "init"/);
    const actual = await import(pathToFileURL(sourcePath).href);

    for (const key of ['run', 'missing', 'nil', 'bad']) {
      for (const failAt of [null, 'define-key', 'lookup-key', 'arg', 'call']) {
        assert.deepEqual(
          observe(actual.dispatchStatement, [key, 7], failAt),
          observe(oracle.dispatchStatement, [key, 7], failAt),
          `O${opt} dispatchStatement key=${key} failAt=${failAt}`);
      }
      for (const failAt of [null, 'empty-key', 'empty-arg']) {
        assert.deepEqual(
          observe(actual.emptyObjectStatement, [key, 9], failAt),
          observe(oracle.emptyObjectStatement, [key, 9], failAt),
          `O${opt} emptyObjectStatement key=${key} failAt=${failAt}`);
      }
      for (const limit of [0, 2]) {
        for (const failAt of [null, 'loop-define', 'loop-key', 'loop-arg', 'loop-call', 'body']) {
          assert.deepEqual(
            observe(actual.hoistedLoopInit, [key, 3, limit], failAt),
            observe(oracle.hoistedLoopInit, [key, 3, limit], failAt),
            `O${opt} hoistedLoopInit key=${key} limit=${limit} failAt=${failAt}`);
        }
      }
      for (const failAt of [null, 'nested-key', 'nested-arg', 'nested-call', 'chain-define', 'chain-key', 'chain-call']) {
        assert.deepEqual(
          observe(actual.chainedAndDotted, [key, 5], failAt),
          observe(oracle.chainedAndDotted, [key, 5], failAt),
          `O${opt} chainedAndDotted key=${key} failAt=${failAt}`);
      }
      for (const failAt of [null, 'init-define', 'init-key', 'init-arg', 'init-call',
                            'assign-define', 'assign-key', 'assign-arg', 'assign-call']) {
        assert.deepEqual(
          observe(actual.valuePositions, [key, 11], failAt),
          observe(oracle.valuePositions, [key, 11], failAt),
          `O${opt} valuePositions key=${key} failAt=${failAt}`);
      }
    }
  }
} finally {
  rmSync(temporary, {recursive: true, force: true});
}
