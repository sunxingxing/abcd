// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, build] = process.argv.slice(2);
const work = mkdtempSync(join(build, 'abcd-close-continuation-'));
const source = `export async function run(items, actions, token) {
  try {
    for (const item of items) {
      if (actions.stop(item)) return;
      await actions.step(item);
    }
  } finally {
    if (token !== null) actions.cleanup(token);
  }
  return actions.done();
}`;

async function observe(run, stop, token, fault) {
  const log = [];
  const error = new Error(fault);
  const event = (name, ...args) => {
    log.push([name, ...args]);
    if (name === fault) throw error;
  };
  const items = {[Symbol.iterator]() {
    event('iterator');
    let item = 0;
    return {
      next() { event('next'); return {value: ++item, done: item > 2}; },
      get return() {
        event('get return');
        return () => { event('close'); return {}; };
      },
    };
  }};
  const actions = {
    stop(item) { event('stop', item); return item === stop; },
    async step(item) { await Promise.resolve(); event('step', item); },
    cleanup(value) { event('cleanup', value); },
    done() { event('done'); return 'finished'; },
  };
  try {
    return {log, value: await run(items, actions, token)};
  } catch (caught) {
    assert.equal(caught, error);
    return {log, threw: true};
  }
}

try {
  const input = join(work, 'continuation.js');
  writeFileSync(input, source);
  const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
  for (const level of [0, 2]) {
    const abc = join(work, `continuation-O${level}.abc`);
    const out = join(work, `O${level}`);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
      `--opt-level=${level}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record?.source_failure));
    const recovered = (await import(pathToFileURL(join(out, record.source)))).run;
    for (const stop of [0, 1, 2]) {
      for (const token of [null, undefined, 'value']) {
        for (const fault of ['', 'iterator', 'next', 'stop', 'step', 'get return', 'close', 'done']) {
          const label = JSON.stringify({level, stop, token, fault});
          assert.deepEqual(await observe(recovered, stop, token, fault),
            await observe(original, stop, token, fault), label);
        }
      }
    }
  }
} finally {
  rmSync(work, {recursive: true, force: true});
}
