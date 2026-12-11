// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'for-in-source-tests-'));
const source = `
export function run(object, observe) {
  for (const key in object) {
    const value = object[key];
    if (key == null) continue;
    observe("key", key, value);
    observe("undefined", key === undefined);
    observe("nested", !(key !== undefined));
    if (!key) observe("empty key", key);
  }
}
`;
const load = async text => (await import(`data:text/javascript,${encodeURIComponent(text)}`)).run;

function trace(run, keys, inherited, fault) {
  const events = [];
  const thrown = {};
  const at = (site, ...values) => {
    events.push([site, ...values]);
    if (site === fault) throw thrown;
  };
  const proto = Object.create(null);
  if (inherited) Object.defineProperty(proto, 'inherited', {
    enumerable: true,
    get() { at('read', 'inherited'); return 'prototype value'; },
  });
  const object = Object.create(proto);
  for (const key of keys) Object.defineProperty(object, key, {
    enumerable: true,
    get() { at('read', key); return `value for ${key}`; },
  });
  try {
    run(object, at);
    return {events, threw: false};
  } catch (error) {
    assert.equal(error, thrown);
    return {events, threw: true};
  }
}

try {
  const original = await load(source);
  const input = join(directory, 'fixture.mjs');
  writeFileSync(input, source);
  let comparisons = 0;
  for (const opt of [0, 2]) {
    const output = join(directory, `O${opt}`);
    const abc = output + '.abc';
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
      `--opt-level=${opt}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record);
    assert.equal(record.source_complete, true, `O${opt}: ${JSON.stringify(record.source_failure)}`);
    const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
    for (const keys of [[], [''], ['a'], ['10', '2', 'x', '']]) {
      for (const inherited of [false, true]) {
        for (const fault of [undefined, 'read', 'key', 'undefined', 'nested', 'empty key']) {
          assert.deepEqual(trace(recovered, keys, inherited, fault), trace(original, keys, inherited, fault),
            `O${opt}/${JSON.stringify(keys)}/${inherited}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(JSON.stringify({comparisons}));
} finally {
  rmSync(directory, {recursive: true, force: true});
}
