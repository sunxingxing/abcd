// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, build = tmpdir()] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-captured-literal-phi-arms-'));

async function compareCapturedLiteralPhiArms() {
  const observe = (take, mode, index, count, fault) => {
    const events = [];
    const failure = {};
    const event = (name, value) => {
      events.push(name);
      if (events.length === fault) throw failure;
      return value;
    };
    const target = {
      create() { assert.equal(this, target); event('create'); },
      height(value) { assert.equal(this, target); event(['height', value]); },
      get emit() {
        return event('emit lookup', function (object) {
          assert.equal(this, target);
          return event('emit call', Object.entries(object));
        });
      },
    };
    const source = {totalCount() { assert.equal(this, source); return event('count', count); }};
    const input = {
      get mode() {
        Object.defineProperty(target, 'emit', {value() { assert.fail('member looked up again'); }});
        return event('mode', mode);
      },
      get dataSource() { return event('data', count === null ? null : source); },
    };
    const metrics = {
      get read() {
        return event('read lookup', function (value) {
          assert.equal(this, metrics);
          return event(['read member', value], value);
        });
      },
    };
    function read(value) {
      assert.equal(this, undefined);
      return event(['read function', value], value);
    }
    try {
      return {value: take(target, input, index, metrics, read)(), events};
    } catch (error) {
      assert.equal(error, failure);
      return {threw: true, events};
    }
  };
  let comparisons = 0;
  for (const [name, read] of [['member', 'api.read'], ['direct', 'read']]) {
    const last = '(view.dataSource?.totalCount() || 0) - 1';
    const source = `const gutter = mode => 3;
      export function take(sink, view, index, api, read) {
        return () => {
          sink.create();
          sink.height("auto");
          return sink.emit(view.mode === "small"
            ? {start: ${read}(0), end: ${read}(0), top: ${read}(index !== 0 ? 6 : 0),
               bottom: ${read}(index !== ${last} ? 6 : 0)}
            : {top: ${read}(0), bottom: ${read}(0), start: ${read}(index !== 0 ? gutter(view.mode) / 2 : 0),
               end: ${read}(index !== ${last} ? gutter(view.mode) / 2 : 0)});
        };
      }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).take;
    const input = join(directory, `captured-phi-literal-${name}.js`);
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const label = `captured-phi-literal-${name}-O${opt}`;
      const output = join(directory, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [output + '.abc', output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, row.source)))).take;
      for (const mode of ['small', 'large']) for (const index of [0, 1, 2]) for (const count of [null, 0, 3]) {
        const {events} = observe(original, mode, index, count, 0);
        for (let fault = 0; fault <= events.length; ++fault) {
          assert.deepEqual(observe(actual, mode, index, count, fault), observe(original, mode, index, count, fault),
            `${label}/${mode}/${index}/${count}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

try {
  const comparisons = await compareCapturedLiteralPhiArms();
  console.log(`Captured literal Phi arms: ${comparisons} behavior comparisons passed`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
