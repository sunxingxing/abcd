// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const dir = mkdtempSync(join(process.cwd(), 'numeric-enum-'));

async function recover(source, level, label) {
  const file = join(dir, label);
  writeFileSync(file + '.ts', source);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
    '--opt-level=' + level, '--output=' + file + '.abc', file + '.ts']);
  execFileSync(engine, [file + '.abc', file, '--debug-artifacts', '--workers', '8']);
  const record = JSON.parse(readFileSync(join(file, 'manifest.json'))).records.find(r => r.source_status !== 2);
  assert.equal(record.source_status, 0, JSON.stringify(record.source_failure));
  assert.ok(record.source.endsWith('.mjs'));
  const text = readFileSync(join(file, record.source), 'utf8');
  const mod = await import('data:text/javascript;base64,' + Buffer.from(text).toString('base64') + '#' + label);
  return {text, mod};
}

try {
  for (const level of [0, 2]) {
    const {text, mod} = await recover(`
      export enum Stage { Cold, Warm = 4, Hot = 4, Last = -3 }
      export enum Mode { Off, On }
      export enum Labels { Low = "low", High = "high" }
      export function pick(k: number) { return Stage[k]; }
    `, level, 'enums' + level);
    assert.match(text, /\/\/ enum Stage \{\n\/\/   Cold = 0,\n\/\/   Warm = 4,\n\/\/   Hot = 4,\n\/\/   Last = -3,/);
    assert.match(text, /\/\/ enum Mode \{\n\/\/   Off = 0,\n\/\/   On = 1,/);
    assert.doesNotMatch(text, /\/\/ enum Labels/);
    assert.match(text, /\.Cold = 0; \w+\[0\] = "Cold";/);
    // Recompile only the recovered declarations to check that the comments
    // describe the same mutable mappings as the executable JS.
    const declarations = text.split('\n').filter(line => /^\/\/ (enum |  |})/.test(line))
      .map(line => line.slice(3).replace(/^enum /, 'export enum ')).join('\n');
    const roundTrip = await recover(declarations, level, 'declarations' + level);
    assert.deepEqual(roundTrip.mod.Stage, mod.Stage);
    assert.deepEqual(roundTrip.mod.Mode, mod.Mode);
    assert.deepEqual(mod.Stage, {Cold: 0, Warm: 4, Hot: 4, Last: -3, 0: 'Cold', 4: 'Hot', '-3': 'Last'});
    assert.deepEqual(mod.Mode, {Off: 0, On: 1, 0: 'Off', 1: 'On'});
    assert.equal(mod.pick(4), 'Hot');
    mod.Stage[4] = 'changed';
    assert.equal(mod.pick(4), 'changed');
    const negative = await recover(`
      export let Foreign = {};
      export let Other = {};
      (function Foreign(t) { t.Hit = 0; t[0] = "Hit"; })(Other);
      export let Table;
      (function Table(t) { t.Item = 5; t[6] = "Item"; })(Table || (Table = {}));
      export let Events;
      (function Events(t) { t.Open = 8; t[8] = "Open"; t.extra = true; })(Events || (Events = {}));
    `, level, 'ordinary' + level);
    assert.doesNotMatch(negative.text, /\/\/ enum /);
    assert.deepEqual(negative.mod.Foreign, {});
    assert.deepEqual(negative.mod.Other, {Hit: 0, 0: 'Hit'});
    assert.deepEqual(negative.mod.Table, {Item: 5, 6: 'Item'});
    assert.deepEqual(negative.mod.Events, {Open: 8, 8: 'Open', extra: true});
  }
  for (const count of [200, 201, 400]) {
    const entries = Array.from({length: count}, (_, i) => 'Key' + i + ' = ' + (i * 2));
    const {text, mod} = await recover('export enum Index {' + entries.join(',') + '}', 2, 'wide' + count);
    assert.equal(text.match(/^\/\/   Key/gm)?.length, count);
    for (let i = 0; i < count; ++i) assert.equal(mod.Index[i * 2], 'Key' + i);
  }
} finally {
  rmSync(dir, {recursive: true, force: true});
}
