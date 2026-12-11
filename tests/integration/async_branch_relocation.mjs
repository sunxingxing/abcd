// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, disassembler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'async-branch-relocation-'));
const branchAt = (assembly, width, delta) => assembly.split('\n').some(line => {
  const raw = line.match(/\bjmp\s+.*\[IMM(8|16)\].*\[(0x[\da-f]+(?: 0x[\da-f]+)+)\]/i);
  if (!raw || Number(raw[1]) !== width) return false;
  const [, low, high = 0] = raw[2].split(' ').map(Number);
  const encoded = low | (high << 8);
  return (encoded << (32 - width) >> (32 - width)) === delta;
});

async function trace(run, count, condition, failure) {
  const events = [];
  const error = new Error(failure);
  function call(label) {
    return () => {
      events.push(['call', label]);
      if (failure === 'call') throw error;
      return {get then() {
        events.push(['get then', label]);
        return (resolve, reject) => {
          events.push(['await', label]);
          if (failure === 'await') reject(error);
          else resolve(null);
        };
      }};
    };
  }
  try {
    await run(count, condition, call('first'), call('second'), (index, selected) => {
      events.push(['tap', index, selected]);
      if (failure === 'tap' && index === 1) throw error;
    });
    events.push('completed');
  } catch (reason) {
    assert.equal(reason, error);
    events.push('original rejection');
  }
  return events;
}

try {
  const cases = [
    [7, 2, 8, -121],
    [8, 0],
    [8, 2, 8, -127],
    [9, 2, 16, -133],
  ];
  for (const [taps, level, width, delta] of cases) {
    const name = `taps${taps}-O${level}`;
    const file = join(directory, name + '.mjs');
    const abc = join(directory, name + '.abc');
    const pa = join(directory, name + '.pa');
    const output = join(directory, name);
    const source = `export async function run(n, cond, first, second, tap) {
      for (let i = 0; i < n; ++i) {
        ${'tap(i, cond);\n'.repeat(taps)}
        if (cond) await first();
        else await second();
      }
    }`;
    writeFileSync(file, source);
    const js = join(directory, name + '.js');
    writeFileSync(js, source);
    execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24', `--opt-level=${level}`,
      `--output=${abc}`, js]);
    if (width) {
      execFileSync(disassembler, ['--verbose', abc, pa]);
      assert.ok(branchAt(readFileSync(pa, 'utf8'), width, delta), name);
    }
    execFileSync(engine, [abc, output, '--workers', '8', '--value-source', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(entry => entry.source_status !== 2);
    assert.equal(record?.source_complete, true, `${name}: ${JSON.stringify(record)}`);
    const {run: original} = await import(pathToFileURL(file));
    const {run: restored} = await import(pathToFileURL(join(output, record.source)));
    for (const [count, condition, failure] of [
      [0, true], [1, true], [3, false], [3, true], [2, false, 'call'],
      [2, true, 'await'], [2, true, 'tap'],
    ]) {
      assert.deepEqual(await trace(restored, count, condition, failure),
        await trace(original, count, condition, failure), name);
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
