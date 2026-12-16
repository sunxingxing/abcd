// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, input, build, mode] = process.argv.slice(2);
const work = mkdtempSync(join(build, 'awaited-selection-'));

async function compiled(level) {
  const source = join(work, 'run.mjs');
  const abc = join(work, `run-${level}.abc`);
  const output = join(work, `compiled-${level}`);
  writeFileSync(source, `export async function run(target, checker, kinds, item, previous) {
    return await target.select(item && !(await checker.matches(item?.key))
      ? item : previous, kinds.choice);
  }`);
  execFileSync(input, ['--module', '--merge-abc', '--extension=js', '--target-api-version=13', '--record-name=run',
    '--opt-level=' + level, `--output=${abc}`, source]);
  execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
  const record = records.find(row => row.planned_source === 'sources/run.mjs');
  assert.ok(record?.source_complete, JSON.stringify(record?.source_failure));
  const recovered = await import(pathToFileURL(join(output, record.source)));
  const original = await import(pathToFileURL(source));
  return [recovered.run, original.run];
}

async function expected(target, checker, kinds, item, previous) {
  // The original member is fetched before the first test. The value of
  // its argument is selected after the optional key read and await.
  const call = target.select;
  let selected = previous;
  if (item && !(await checker.matches(item.key))) selected = item;
  return await Reflect.apply(call, target, [selected, kinds.choice]);
}

async function observe(run, presence, current, fault) {
  const events = [];
  const failure = {fault};
  const step = (name, value) => {
    events.push([name, value]);
    if (name === fault) throw failure;
  };
  const previous = {};
  const item = {get key() {step('key'); return 13;}};
  const target = {get select() {
    step('get member');
    return function (selected, kind) {
      assert.equal(this, target);
      assert.equal(kind, 17);
      assert.ok(selected === item || selected === previous);
      step('call member', selected === item ? 'item' : 'previous');
      return selected === item;
    };
  }};
  const checker = {get matches() {
    step('get check');
    return async function (key) {
      assert.equal(this, checker);
      step('call check', key);
      await Promise.resolve();
      Object.defineProperty(target, 'select', {value() {
        throw new Error('member was read again after resume');
      }});
      step('resume check');
      return current;
    };
  }};
  const kinds = {get choice() {step('type'); return 17;}};
  const value = {missing: undefined, null: null, false: false, present: item}[presence];
  try {
    return {events, result: await run(target, checker, kinds, value, previous)};
  } catch (error) {
    if (error !== failure) throw error;
    return {events, fault};
  }
}

try {
  assert.equal(mode, '--compiled');
  const runs = [...await compiled(1), ...await compiled(2)];
  for (const item of ['missing', 'null', 'false', 'present'])
    for (const current of [false, true])
      for (const fault of [null, 'get member', 'get check', 'key', 'call check', 'resume check', 'type', 'call member']) {
        const events = await observe(expected, item, current, fault);
        for (const run of runs)
          assert.deepEqual(await observe(run, item, current, fault), events, `${item}/${current}/${fault}`);
      }
} finally {
  rmSync(work, {recursive: true, force: true});
}
