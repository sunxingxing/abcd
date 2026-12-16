// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {copyFileSync, mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, fixture] = process.argv.slice(2);
const scenarios = ['normal', 'seed-first', 'seed-second', 'coercion'];

async function evaluate(file, scenario) {
  const events = [];
  const sentinel = new RangeError('test sentinel');
  let site = 'module';
  const result = (name, call) => {
    try {
      const value = call();
      events.push([site, name, 'return', value]);
      return value;
    } catch (error) {
      events.push([site, name, 'throw', error.name, error === sentinel]);
      return error.name;
    }
  };
  function inspect(read, update) {
    events.push([site, 'signature', read.name, read.length, update.name, update.length]);
    result('missing read', () => read());
    result('supplied read', () => read(19));
    result('missing first update', () => update(undefined, 7));
    result('missing second update', () => update(13));
    const operand = {[Symbol.toPrimitive]() {
      events.push([site, 'coercion']);
      if (scenario === 'coercion') throw sentinel;
      return 4;
    }};
    return result('supplied update', () => update(operand, 2));
  }
  const seed = (read, update, index) => {
    events.push([site, 'seed', index]);
    inspect(read, update);
    if ((scenario === 'seed-first' && index === 0) || (scenario === 'seed-second' && index === 1)) throw sentinel;
    return index === 0 ? 3 : 5;
  };
  globalThis.inspectCapturedDefaults = inspect;
  globalThis.seedCapturedDefaults = seed;
  try {
    const module = await import(`${pathToFileURL(file)}?${scenario}`);
    events.push([site, 'early', module.early]);
    inspect(module.read, module.update);
    for (const label of ['first activation', 'second activation']) {
      site = label;
      const {read, update, early} = module.make(inspect, seed);
      events.push([site, 'early', early]);
      inspect(read, update);
      result('later read', () => read());
    }
    site = 'module';
    result('later module read', () => module.read());
  } catch (error) {
    assert.equal(error, sentinel);
    events.push([site, 'seed escaped']);
  } finally {
    delete globalThis.inspectCapturedDefaults;
    delete globalThis.seedCapturedDefaults;
  }
  return events;
}

const directory = mkdtempSync(join(tmpdir(), 'abcd-captured-default-tdz-'));
try {
  const oracle = join(directory, 'oracle.mjs');
  copyFileSync(fixture, oracle);
  const expected = new Map();
  for (const scenario of scenarios) expected.set(scenario, await evaluate(oracle, scenario));
  let comparisons = 0;
  for (const level of [0, 1, 2]) {
    const abc = join(directory, `O${level}.abc`);
    const output = join(directory, `O${level}`);
    execFileSync(compiler, ['--module', '--merge-abc', `--opt-level=${level}`, '--output', abc, fixture]);
    execFileSync(engine, [abc, output, '--value-source']);
    const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record));
    for (const scenario of scenarios) {
      const events = await evaluate(join(output, record.source), scenario);
      assert.deepEqual(events, expected.get(scenario), `O${level} ${scenario}`);
      comparisons += events.length;
    }
  }
  console.log(`${comparisons} O0/O2 captured-default trace events`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
