// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-async-empty-try-'));
const code = `export async function run(values, report) {
  let result;
  try {
    for (const value of await values) result = value;
  } catch (error) {
    report(error, result);
  }
  return result;
}`;

async function observe(run, count, fault, failAt, reportThrows) {
  const trace = [];
  const marker = new RangeError('source exception');
  const reportError = new Error('report exception');
  const event = (name, index) => {
    trace.push([name, index]);
    if (name === fault && (index === undefined || index === failAt)) throw marker;
  };
  let index = 0;
  const iterator = {
    get next() {
      event('next getter');
      return function () {
        assert.equal(this, iterator);
        const current = index++;
        event('next', current);
        if (fault === 'primitive' && current === failAt) return 0;
        return {
          get done() { event('done', current); return current >= count; },
          get value() { event('value', current); return current + 1; },
        };
      };
    },
    get return() {
      event('return getter');
      return function () { event('return'); return {}; };
    },
  };
  const iterable = {
    get [Symbol.iterator]() {
      event('iterator getter');
      return function () { assert.equal(this, iterable); event('acquire'); return iterator; };
    },
  };
  const input = {then(resolve, reject) {
    event('settle');
    if (fault === 'rejection') reject(marker);
    else resolve(iterable);
  }};
  const report = (error, saved) => {
    assert.ok(error === marker || error instanceof TypeError);
    trace.push(['catch', error === marker ? 'marker' : 'TypeError', saved]);
    if (reportThrows) throw reportError;
  };
  try {
    return {trace, result: await run(input, report)};
  } catch (error) {
    assert.equal(error, reportError);
    return {trace, threw: true};
  }
}

try {
  const source = join(directory, 'loop.js');
  writeFileSync(source, code);
  const original = (await import('data:text/javascript,' + encodeURIComponent(code))).run;
  let comparisons = 0;
  for (const api of [12, 18]) for (const opt of [0, 1, 2]) {
    const label = `api${api}-O${opt}`;
    const output = join(directory, label), abc = `${output}.abc`;
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
      `--opt-level=${opt}`, `--output=${abc}`, source]);
    execFileSync(structure, [abc, output, '--debug-artifacts']);
    const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
    const record = records.find(entry => entry.source_status !== 2);
    assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
    const {run} = await import(pathToFileURL(join(output, record.source)));
    for (const count of [0, 1, 3]) for (const reportThrows of [false, true]) {
      for (const fault of [null, 'rejection', 'iterator getter', 'acquire', 'next getter', 'next',
        'primitive', 'done', 'value']) for (const failAt of [0, 1]) {
        const args = [count, fault, failAt, reportThrows];
        assert.deepEqual(await observe(run, ...args), await observe(original, ...args), `${label} ${args.join(' ')}`);
        ++comparisons;
      }
    }
  }
  console.log(`${comparisons} async empty-range source comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
