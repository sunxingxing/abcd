// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync, spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, fixture] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-class-self-async-'));

async function run(Type, mode) {
  assert.equal(Type.self, Type);
  const events = [], marker = {};
  let resolve;
  const pending = new Promise(value => { resolve = value; });
  Object.defineProperty(Type, 'echo', {
    get() {
      events.push('getter');
      if (mode === 'getter') throw marker;
      return function (value) {
        assert.equal(this, Type);
        events.push(['call', value]);
        if (mode === 'call') throw marker;
        if (mode === 'reject') return Promise.reject(marker);
        return pending;
      };
    },
    configurable: true,
  });
  const result = Type.run.call({}, 27);
  Type.state = 34;
  resolve(51);
  try {
    const value = await result;
    events.push(['resolve', value === marker ? 'original error' : value]);
  } catch (error) {
    events.push(['reject', error === marker ? 'original error' : error.name]);
  }
  return events;
}

try {
  let compared = 0;
  const reference = readFileSync(fixture, 'utf8');
  for (const level of [0, 1, 2]) {
    const output = join(directory, `O${level}`), abc = output + '.abc';
    execFileSync(compiler, ['--extension=ts', '--module', '--merge-abc', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${abc}`, fixture]);
    execFileSync(engine, [abc, output, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const [record] = records.filter(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record));
    const {methods} = JSON.parse(readFileSync(join(output, record.metadata), 'utf8'));
    const members = methods.filter(method => method.runtime_name === 'run' && method.initial_kind === 'async');
    assert.equal(members.length, 2);
    for (const {entity} of members) {
      const result = spawnSync(engine, [abc, join(directory, `profile-${level}-${entity}`),
        '--value-source', '--performance-method', String(entity)], {encoding: 'utf8'});
      assert.equal(result.status, 0, result.stderr);
      const profile = result.stderr.trim().split('\n').map(line => JSON.parse(line))
        .find(report => report.method_performance === entity);
      assert.ok(profile && !profile.dropped);
      assert.equal(profile.samples.filter(sample => sample.phase === 'read' && sample.caller === 'method').length, 1);
    }
    const emitted = pathToFileURL(join(output, record.source));
    const nested = await import(emitted.href + '#nested');
    const nestedReference = await import('data:text/javascript,' + encodeURIComponent(reference) + '#nested');
    const runNested = ({AsyncEnv}) => {
      const events = [];
      const Child = AsyncEnv.nested(() => { events.push('seed'); return 8; });
      const child = new Child();
      return [events, child.read(true), child.read(false) === AsyncEnv];
    };
    globalThis.$value1 = 11;
    try {
      assert.deepEqual(runNested(nested), runNested(nestedReference));
    } finally {
      delete globalThis.$value1;
    }
    for (const name of ['AsyncEnv', 'HandledEnv']) {
      for (const mode of ['resolve', 'reject', 'getter', 'call']) {
        const query = `#${name}-${mode}`;
        const expected = await import('data:text/javascript,' + encodeURIComponent(reference) + query);
        const actual = await import(emitted.href + query);
        assert.deepEqual(await run(actual[name], mode), await run(expected[name], mode),
          `O${level}/${name}/${mode}`);
        ++compared;
      }
    }
  }
  console.log(`${compared} class-self async comparisons`);
} finally { rmSync(directory, {recursive: true, force: true}); }
