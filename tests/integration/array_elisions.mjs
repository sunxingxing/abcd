// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'array-elisions-'));
const variants = [
  ['empty', 'return [];'],
  ['allHoles', 'return [,,,];'],
  ['interior', 'return [,effect(1),,effect(2)];'],
  ['trailing', 'return [effect(1),,effect(2),,,];'],
  ['buffered', 'return [12,,23,,,];'],
  ['spreadTail', 'return [...effect(1),,];'],
  ['spreadInterior', 'return [,,...effect(1),,effect(2),,];'],
  ['protected', 'try { return [,effect(1),,,]; } catch (reason) { return reason; }'],
];
const load = async text => (await import(`data:text/javascript,${encodeURIComponent(text)}`)).make;

function trace(make, name, size, fault) {
  const events = [];
  const thrown = {};
  const effect = site => {
    events.push(['effect', site]);
    if (site === fault) throw thrown;
    if (!name.startsWith('spread') || site !== 1) return site === 1 ? undefined : 'value';
    return {
      [Symbol.iterator]() {
        events.push('iterator');
        let index = 0;
        return {
          next() {
            events.push(['next', index]);
            if (fault === 'iterator') throw thrown;
            if (index >= size) return {done: true};
            return {done: false, value: index++ ? 'item' : undefined};
          },
        };
      },
    };
  };
  try {
    const value = make(effect);
    if (value === thrown) return [events, 'caught exact exception'];
    assert.ok(Array.isArray(value));
    const descriptors = Object.getOwnPropertyDescriptors(value);
    const ownKeys = Reflect.ownKeys(value);
    const proto = Object.create(Array.prototype, {0: {value: 'inherited'}});
    Object.setPrototypeOf(value, proto);
    return [events, 'result', descriptors, ownKeys, value[0]];
  } catch (error) {
    assert.equal(error, thrown);
    return [events, 'escaped exact exception'];
  }
}

let comparisons = 0;
try {
  for (const [name, body] of variants) {
    const js = `export function make(effect) { ${body} }`;
    const original = await load(js);
    const input = join(directory, `${name}.js`);
    writeFileSync(input, js);
    for (const level of [0, 1, 2]) {
      const record = `${name}-O${level}`;
      const abc = join(directory, `${record}.abc`);
      const out = join(directory, record);
      execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=24',
        `--opt-level=${level}`, `--record-name=${record}`, '--output', abc, input]);
      execFileSync(engine, ['d', abc, '-o', out, '--workers', '8', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const entry = manifest.records.find(record => record.source_status !== 2);
      assert.equal(entry.source_complete, true, JSON.stringify(entry.source_failure));
      const restored = await load(readFileSync(join(out, entry.source), 'utf8'));
      for (const size of [0, 1, 3]) for (const fault of [null, 1, 2, 'iterator']) {
        assert.deepEqual(trace(restored, name, size, fault), trace(original, name, size, fault),
          `${record}, size=${size}, fault=${fault}`);
        comparisons++;
      }
    }
  }
  console.log(`Array elisions: ${comparisons} behavior comparisons passed`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
