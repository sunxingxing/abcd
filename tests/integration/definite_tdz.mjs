// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, fixture] = process.argv.slice(2);
const nativeError = ReferenceError;
const expected = await import('data:text/javascript,' + encodeURIComponent(readFileSync(fixture, 'utf8')));
const temporary = mkdtempSync(join(tmpdir(), 'abcd-definite-tdz-'));

function observe(run, choice, failAt) {
  const log = [];
  const failure = {}, result = {};
  const classify = value => {
    if (value === failure) return 'user failure';
    if (value === result) return 'callback result';
    if (value instanceof nativeError) {
      // A definite guard carries its encoded name. A recovered captured local
      // may have a generated binding name but must still throw the native error.
      return ['ReferenceError', value.message.includes("'pending'")];
    }
    return value;
  };
  const visit = value => {
    log.push(['visit', classify(value)]);
    if (value === failAt) throw failure;
    return result;
  };
  try {
    const output = run(visit, choice);
    log.push(['return', classify(typeof output === 'function' ? output() : output)]);
  } catch (error) { log.push(['throw', classify(error)]); }
  return log;
}

try {
  let comparisons = 0;
  for (const api of [12, 24]) for (const level of [0, 1, 2]) {
    const name = `api${api}-O${level}`;
    const abc = join(temporary, `${name}.abc`);
    const out = join(temporary, name);
    execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
      `--opt-level=${level}`, '--output', abc, fixture]);
    execFileSync(engine, [abc, out, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
    const [record] = records.filter(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record));
    const actual = await import(pathToFileURL(join(out, record.source)));
    globalThis.ReferenceError = function() { throw new Error('global constructor lookup'); };
    for (const method of Object.keys(expected)) for (const choice of [0, 1, 2, 3]) {
      for (const failAt of [undefined, 'before', 'capture', 'normal', 'finally', 0]) {
        assert.deepEqual(observe(actual[method], choice, failAt), observe(expected[method], choice, failAt),
          `${name}/${method}/${choice}/${failAt}`);
        ++comparisons;
      }
    }
  }
  console.log(`${comparisons} definite TDZ trace comparisons`);
} finally {
  globalThis.ReferenceError = nativeError;
  rmSync(temporary, {recursive: true, force: true});
}
