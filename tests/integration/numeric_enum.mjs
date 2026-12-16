// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const dir = mkdtempSync(join(process.cwd(), 'numeric-enum-'));

async function recover(source, level, label, api = 18) {
  const file = join(dir, label);
  writeFileSync(file + '.ts', source);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=' + api,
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
  for (const api of [18, 24]) for (const level of [0, 1, 2]) {
    const events = [];
    globalThis.measure = key => { events.push(key); return 20; };
    globalThis.options = {get width() { events.push('read'); return 7; }};
    const {text, mod} = await recover(`
      export enum Stage { Cold, Warm = 4, Hot = 4, Last = -3 }
      export enum Mode { Off, On }
      export enum Labels { Low = "low", High = "high", Alias = Low, Empty = "", Mark = "A\\nB" }
      export enum Hybrid { Tag = "tag", Rank = 3, Label = "三", Alias = 3 }
      export enum Calculated {
        Start = measure("width"),
        Derived = options.width * 2,
        Following = Start + 5,
        Flag = 1 << 3,
        Branch = Start > 0 ? 6 : 9,
        Label = "end"
      }
      export function pick(k: number) { return Stage[k]; }
    `, level, 'enums' + api + '-' + level, api);
    assert.match(text, /\/\/ enum Stage \{\n\/\/   Cold = 0,\n\/\/   Warm = 4,\n\/\/   Hot = 4,\n\/\/   Last = -3,/);
    assert.match(text, /\/\/ enum Mode \{\n\/\/   Off = 0,\n\/\/   On = 1,/);
    assert.match(text, /\/\/ enum Labels \{/);
    assert.match(text, /\/\/   Empty = "",/);
    assert.match(text, /\/\/ enum Hybrid \{/);
    assert.match(text, /\/\/ enum Calculated \{/);
    assert.match(text, /\/\/   Start = measure\("width"\),/);
    assert.match(text, /\/\/   Following = Calculated\.Start \+ 5,/);
    assert.deepEqual(events, ['width', 'read']);
    assert.match(text, /\/\/   Alias = Labels\.Low,/);
    assert.deepEqual(mod.Labels, {Low: 'low', High: 'high', Alias: 'low', Empty: '', Mark: 'A\nB'});
    assert.deepEqual(mod.Hybrid, {Tag: 'tag', Rank: 3, Label: '三', Alias: 3, 3: 'Alias'});
    assert.deepEqual(mod.Calculated, {
      Start: 20, Derived: 14, Following: 25, Flag: 8, Branch: 6, Label: 'end',
      20: 'Start', 14: 'Derived', 25: 'Following', 8: 'Flag', 6: 'Branch',
    });
    assert.match(text, /\.Cold = 0; \w+\[0\] = "Cold";/);
    // Recompile only the recovered declarations to check that the comments
    // describe the same mutable mappings as the executable JS.
    const declarations = text.split('\n').filter(line => /^\/\/ (enum |  |})/.test(line))
      .map(line => line.slice(3).replace(/^enum /, 'export enum ')).join('\n');
    const roundTrip = await recover(declarations, level, 'declarations' + api + '-' + level, api);
    assert.deepEqual(roundTrip.mod.Stage, mod.Stage);
    assert.deepEqual(roundTrip.mod.Mode, mod.Mode);
    assert.deepEqual(roundTrip.mod.Labels, mod.Labels);
    assert.deepEqual(roundTrip.mod.Hybrid, mod.Hybrid);
    assert.deepEqual(roundTrip.mod.Calculated, mod.Calculated);
    assert.deepEqual(events, ['width', 'read', 'width', 'read']);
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
      export let Pair;
      (function Pair(t) { t.Low = "low"; t.High = options.width; })(Pair || (Pair = {}));
      export let Events;
      (function Events(t) { t.Open = 8; t[8] = "Open"; t.extra = true; })(Events || (Events = {}));
    `, level, 'ordinary' + api + '-' + level, api);
    assert.doesNotMatch(negative.text, /\/\/ enum /);
    assert.deepEqual(negative.mod.Foreign, {});
    assert.deepEqual(negative.mod.Other, {Hit: 0, 0: 'Hit'});
    assert.deepEqual(negative.mod.Table, {Item: 5, 6: 'Item'});
    assert.deepEqual(negative.mod.Pair, {Low: 'low', High: 7});
    assert.deepEqual(negative.mod.Events, {Open: 8, 8: 'Open', extra: true});
  }
  for (const count of [200, 201, 400]) {
    const entries = Array.from({length: count}, (_, i) => 'Key' + i + ' = ' + (i * 2));
    const {text, mod} = await recover('export enum Index {' + entries.join(',') + '}', 2, 'wide' + count);
    assert.equal(text.match(/^\/\/   Key/gm)?.length, count);
    for (let i = 0; i < count; ++i) assert.equal(mod.Index[i * 2], 'Key' + i);
  }
} finally {
  delete globalThis.measure;
  delete globalThis.options;
  rmSync(dir, {recursive: true, force: true});
}
