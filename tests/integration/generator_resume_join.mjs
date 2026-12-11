// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const output = mkdtempSync(join(tmpdir(), 'abcd-generator-resume-join-'));
const choices = [
  ['nullish', 'return (probe.skip() ?? (yield probe.offer())) ? probe.yes() : probe.no();'],
  ['conditional', 'return (probe.flag ? probe.skip() : yield probe.offer()) ? probe.yes() : probe.no();'],
  ['catch', 'try { return probe.skip() ?? (yield probe.offer()); } catch (error) { return probe.caught(error); }'],
  ['yield-entry', 'return yield (probe.flag ? probe.skip() : probe.offer());'],
  ['yield-entry-nested', 'return yield (probe.flag ? (probe.ready ? probe.skip() : probe.yes()) : probe.offer());'],
  ['yield-entry-nullish', 'return yield (probe.skip() ?? probe.offer());'],
  ['yield-entry-catch', 'try { return yield (probe.flag ? probe.skip() : probe.offer()); } catch (error) { return probe.caught(error); }'],
  ['yield-entry-in-catch', 'try { probe.offer(); } catch (error) { return yield (probe.flag ? error : probe.skip()); }'],
  ['yield-entry-loop', 'let value; while (probe.flag) { value = yield (probe.ready ? probe.skip() : probe.offer()); if (value) break; } return value;'],
  ['yield-entry-twice', 'yield (probe.flag ? probe.skip() : probe.offer()); return yield (probe.ready ? probe.yes() : probe.no());'],
  ['yield-entry-finally', 'try { return yield (probe.flag ? probe.skip() : probe.offer()); } finally { probe.yes(); }', [2]],
];

function observe(run, skip, flag, request, value, fail) {
  const events = [];
  const abrupt = new Error('original getter');
  const thrown = {injected: true};
  const step = (event, result) => {
    events.push(event);
    if (event === fail) throw abrupt;
    return result;
  };
  const probe = {
    flag,
    ready: skip == null,
    skip() { assert.equal(this, probe); return step('skip', skip); },
    offer() { assert.equal(this, probe); return step('offer', 'yielded'); },
    yes() { return step('yes', 'truthy'); },
    no() { return step('no', 'falsy'); },
    caught(error) { return step('catch', error === abrupt ? 'original' : error); },
  };
  const iterator = run(probe);
  assert.deepEqual(events, []);
  const call = (operation, argument) => {
    try { return iterator[operation](argument); }
    catch (error) {
      if (error === abrupt) return {error: 'original'};
      if (error === thrown) return {error: 'injected'};
      throw error;
    }
  };
  const results = [call('next', 'ignored'), call(request, request === 'throw' ? thrown : value),
    call('next', 'after completion')];
  return {results, events};
}

try {
  for (const [name, body, optimizations = [0, 2]] of choices) {
    const code = `export function* run(probe) { ${body} }`;
    const input = join(output, `${name}.js`);
    writeFileSync(input, code);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const optimization of optimizations) {
      const directory = join(output, `${name}-O${optimization}`);
      const abc = `${directory}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${optimization}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, directory, '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(directory, 'manifest.json')));
      const record = records.find(record => record.source_status !== 2);
      assert.ok(record?.source_complete, `${directory} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(directory, record.source)));
      for (const skip of [null, undefined, false, 0, 'provided'])
        for (const flag of [false, true])
          for (const request of ['next', 'return', 'throw'])
            for (const value of [undefined, false, 17])
              for (const fail of [undefined, 'skip', 'offer', 'yes', 'no']) {
                const expected = observe(original, skip, flag, request, value, fail);
                // In the O2 fixture the NEXT and RETURN cleanup calls are
                // inside the protected span. If either throws, its handler
                // rethrows into the separate exceptional cleanup call.
                if (name === 'yield-entry-finally' && fail === 'yes' && request !== 'throw')
                  expected.events.push('yes');
                assert.deepEqual(observe(run, skip, flag, request, value, fail), expected,
                  `${name} O${optimization} ${skip} ${flag} ${request} ${value} ${fail}`);
              }
    }
  }
} finally {
  rmSync(output, {recursive: true, force: true});
}
