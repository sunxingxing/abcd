// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [exporter, fixtures] = process.argv.slice(2);
const moduleFrom = path => import(`data:text/javascript;base64,${readFileSync(path).toString('base64')}`);
const expected = await moduleFrom(join(fixtures, 'shared_loop_landings.js'));
const fault = Symbol('original exception');

function run(fn, enter, exit, limit, failAt) {
  const trace = [];
  let iteration = 0;
  function observe(name, value) {
    assert.ok(trace.length < 50, 'loop went past its exit');
    trace.push([name, value, this === undefined]);
    if (trace.length === failAt) throw fault;
  }
  function test(name) {
    observe.call(this, name);
    if (name === 'enter') return enter;
    if (name === 'repeat') return iteration < limit;
    return name === exit && iteration === limit;
  }
  const callback = (name, digit) => function(value = 0) {
    observe.call(this, name, value);
    if (name === 'step') ++iteration;
    return value * 10 + digit;
  };
  try {
    const value = fn(test, callback('step', 2), callback('first', 3), callback('middle', 4), callback('end', 5));
    return {trace, value};
  } catch (error) {
    if (error !== fault) throw error;
    return {trace, error};
  }
}

const bypassAll = (_test, _step, _first, _middle, end) => end();
assert.notDeepEqual(run(bypassAll, false, 'finish', 1, 0), run(expected.run, false, 'finish', 1, 0));

const dir = mkdtempSync(join(tmpdir(), 'abcd-shared-loop-landings-'));
let comparisons = 0;
try {
  for (const opt of [0, 1, 2]) {
    const output = join(dir, `o${opt}`);
    execFileSync(exporter, [join(fixtures, `shared-loop-landings-o${opt}.abc`), output,
      '--debug-artifacts', '--workers', '8']);
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = manifest.records.find(row => row.planned_source === 'sources/shared_loop_landings.mjs');
    assert.equal(record?.source_complete, true, JSON.stringify(record));
    const actual = await moduleFrom(join(output, record.source));
    for (const name of ['run', 'runWithValues']) {
      for (const enter of [false, true]) for (const exit of ['normal', 'shared', 'finish']) {
        for (const limit of [1, 2, 4]) {
          const ordinary = run(expected[name], enter, exit, limit, 0);
          for (let failAt = 0; failAt <= ordinary.trace.length; ++failAt) {
            assert.deepEqual(run(actual[name], enter, exit, limit, failAt),
              run(expected[name], enter, exit, limit, failAt));
            ++comparisons;
          }
        }
      }
    }
  }
} finally {
  rmSync(dir, {recursive: true, force: true});
}
console.log(`${comparisons} loop landing and edge value comparisons passed`);
