// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, fixture] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-deferred-capture-updates-'));
const expected = await import('data:text/javascript,' + encodeURIComponent(readFileSync(fixture, 'utf8')));

function observe(create, choose, empty, failAt) {
  const events = [], marker = {};
  const initialValue = {level: 'initial value'};
  const laterValue = {level: 'later value'};
  let escaped;
  const publish = callback => {
    escaped = callback;
    read('early');
    if (failAt === 'publish') throw marker;
  };
  const read = timing => {
    try {
      const value = escaped();
      events.push([timing, value === initialValue ? 'initial object' : value === laterValue ? 'later object' : value]);
    } catch (error) {
      events.push([timing, error.name]);
    }
  };
  const initial = callback => {
    events.push('initial');
    if (callback) escaped = callback;
    if (escaped) read('during initial');
    if (failAt === 'initial') throw marker;
    return empty ? undefined : initialValue;
  };
  const update = () => {
    events.push('update');
    if (escaped) read('during update');
    if (failAt === 'update') throw marker;
    return laterValue;
  };
  try {
    escaped = create(choose, publish, initial, update);
  } catch (error) {
    events.push(['create threw', error === marker]);
  }
  if (escaped) read('late');
  return events;
}

function observeDecision(collect, stopAt, failAt) {
  const events = [], saved = [];
  const rows = [0, 1, 2, 3].map(i => ({
    width() { events.push(['width', i]); return i === 0 ? 0 : 1; },
    height() { events.push(['height', i]); return i === 1 ? 0 : 1; },
    score(value) { events.push(['score', i, value]); return i * value; },
  }));
  const output = collect(rows, update => {
    const call = saved.length;
    saved.push(update);
    if (call === failAt) throw new Error('visit');
    events.push(['visit', update(call === stopAt ? 1 : -1)]);
  });
  // The callbacks retain distinct iteration cells even after an abrupt exit.
  const late = saved.map(update => update(3));
  return {output, events, late};
}

try {
  let compared = 0;
  for (const level of [0, 1, 2]) {
    const output = join(directory, `O${level}`), abc = output + '.abc';
    execFileSync(compiler, ['--extension=ts', '--module', '--merge-abc', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${abc}`, fixture]);
    execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts', '--value-source']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const [record] = records.filter(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record));
    const actual = await import(pathToFileURL(join(output, record.source)));
    for (const name of ['recursiveReader', 'guardedReader']) {
      const token = {};
      const first = actual[name]({token}, true);
      const second = actual[name]({token: first}, true);
      assert.equal(first(4), token);
      assert.equal(second(2), first);
      assert.equal(first(0), token);
    }
    assert.equal(actual.guardedReader({}, false), undefined);
    for (const stop of [-1, 0, 1]) for (const fail of [-1, 0, 1]) {
      assert.deepEqual(observeDecision(actual.collectUntil, stop, fail),
        observeDecision(expected.collectUntil, stop, fail), `O${level}/decision/${stop}/${fail}`);
      ++compared;
    }
    for (const name of ['make', 'initializeUndefined']) {
      for (const choose of [false, true]) for (const empty of [false, true]) {
        for (const failAt of [undefined, 'publish', 'initial', 'update']) {
          assert.deepEqual(observe(actual[name], choose, empty, failAt), observe(expected[name], choose, empty, failAt),
            `O${level}/${name}/${choose}/${empty}/${failAt}`);
          ++compared;
        }
      }
    }
  }
  console.log(`${compared} deferred capture update comparisons`);
} finally { rmSync(directory, {recursive: true, force: true}); }
