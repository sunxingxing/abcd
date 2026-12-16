// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, build] = process.argv.slice(2);
// With optimization, live loop constants can precede the dead parameter test.
const source = `
export function collect(ignored = undefined) {
  const items = [];
  for (let i = 0; i < 3; ++i) items.push(i * 4 + 7);
  return items;
}
export function sum(n, ignored = void 0) {
  let total = 1;
  for (let i = 0; i < n; ++i) total += i;
  return total;
}
export function ordinary(n, value) {
  value === undefined;
  let total = 1;
  for (let i = 0; i < n; ++i) total += i;
  return total;
}
export function observed(read, value = read()) {
  const items = [];
  for (let i = 0; i < 3; ++i) items.push(i * 4 + 7);
  return [value, items];
}
`;

function observe({collect, sum, ordinary, observed}) {
  const results = [[collect.length, sum.length, ordinary.length, observed.length]];
  for (const args of [[], [undefined], [null], [0], [7]]) {
    let calls = 0;
    const value = observed(() => ++calls, ...args);
    results.push([collect(...args), sum(5, ...args), ordinary(5, ...args), value, calls]);
  }
  const fault = new Error('initializer');
  assert.throws(() => observed(() => { throw fault; }), error => error === fault);
  return results;
}

const dir = mkdtempSync(join(build, 'hoisted-defaults-'));
try {
  const input = join(dir, 'inputs.mjs');
  writeFileSync(input, source);
  const expected = observe(await import(pathToFileURL(input)));
  for (const level of [0, 1, 2]) {
    const out = join(dir, 'O' + level);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--record-name=inputs',
      '--target-api-version=18', '--opt-level=' + level, '--output=' + out + '.abc', input]);
    execFileSync(engine, ['d', out + '.abc', '-o', out, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
    const units = records.filter(record => record.source_status !== 2);
    assert.equal(units.length, 1);
    assert.equal(units[0].source_status, 0, JSON.stringify(units[0].source_failure));
    const emitted = await import(pathToFileURL(join(out, units[0].source)));
    assert.deepEqual(observe(emitted), expected, 'optimization level ' + level);
  }
} finally {
  rmSync(dir, {recursive: true, force: true});
}
