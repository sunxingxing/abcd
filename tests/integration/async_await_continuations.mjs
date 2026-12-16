// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-await-continuations-'));
const source = `
export async function walk(input, process, recurse) {
  for (const entry of input) {
    if (entry.directory) {
      await recurse(entry);
      continue;
    }
    await process(entry);
  }
  return 'done';
}
export async function guarded(input, test, act) {
  for (const entry of input) {
    try {
      if (!(await test(entry))) continue;
      await act(entry);
    } catch (error) {
      if (entry.fatal) throw error;
      continue;
    }
  }
  return 'done';
}
`;

async function observe(run, entries, fault) {
  const trace = [];
  const marker = new Error(fault);
  const input = {
    *[Symbol.iterator]() {
      try {
        for (const entry of entries) {
          trace.push(['next', entry.id]);
          yield entry;
        }
      } finally {
        trace.push(['close']);
      }
    },
  };
  const operation = label => entry => {
    trace.push([label, entry.id]);
    const key = `${label}-${entry.id}`;
    if (fault === key + '-throw') throw marker;
    return fault === key + '-reject' ? Promise.reject(marker) : Promise.resolve(entry.enabled);
  };
  let result;
  try {
    result = await run(input, operation('first'), operation('second'));
  } catch (error) {
    assert.equal(error, marker);
    result = 'original error';
  }
  return {trace, result};
}

async function checkLoopSettlements() {
  const code = `
export async function counted(state) {
  for (let index = 0; ; ++index) {
    if (state.stop(index)) return state.value(index);
    state.step(index);
  }
}
export async function suspended(state) {
  for (let index = 0; ; ++index) {
    if (state.stop(index)) return state.value(index);
    await state.step(index);
  }
}
export async function trailing(state) {
  let index = 0;
  for (; !state.stop(index); ++index) state.step(index);
  return state.value(index);
}
`;
  const input = join(directory, 'settlements.js');
  writeFileSync(input, code);
  const original = await import(`data:text/javascript,${encodeURIComponent(code)}`);
  async function run(method, suspend, count, fault) {
    const trace = [], marker = {};
    let iterations = 0;
    const event = (name, index) => {
      trace.push([name, index]);
      if (`${name}:${index}` === fault) throw marker;
    };
    const state = {
      stop(index) { event('stop', index); return iterations++ === count; },
      step(index) {
        event('step', index);
        if (suspend) return Promise.resolve().then(() => { event('resume', index); });
      },
      value(index) {
        event('value', index);
        return {then(resolve, reject) {
          trace.push(['settle', index]);
          if (fault === 'settle') reject(marker);
          else resolve(index);
        }};
      },
    };
    try { return {trace, value: await method(state)}; }
    catch (error) {
      assert.equal(error, marker);
      return {trace, rejected: true};
    }
  }
  let comparisons = 0;
  for (const api of [18, 24]) for (const level of [0, 1, 2]) {
    const label = `${api}-O${level}`;
    const output = join(directory, `settlements-${label}`);
    const abc = `${output}.abc`;
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
      `--opt-level=${level}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const row = records.find(entry => entry.source_status !== 2);
    assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
    const recovered = await import(pathToFileURL(join(output, row.source)));
    for (const name of ['counted', 'suspended', 'trailing']) for (const count of [0, 1, 4]) {
      for (const fault of ['', 'stop:0', 'stop:2', 'step:0', 'step:3', 'resume:0', 'value:' + count, 'settle']) {
        assert.deepEqual(await run(recovered[name], name === 'suspended', count, fault),
          await run(original[name], name === 'suspended', count, fault), `${label} ${name} ${count} ${fault}`);
        ++comparisons;
      }
    }
  }
  return comparisons;
}

try {
  const input = join(directory, 'loops.js');
  writeFileSync(input, source);
  const original = await import(`data:text/javascript,${encodeURIComponent(source)}`);
  const entries = [
    {id: 1, directory: false, enabled: false, fatal: false},
    {id: 2, directory: true, enabled: true, fatal: false},
    {id: 3, directory: false, enabled: true, fatal: true},
  ];
  const faults = ['', ...[1, 2, 3].flatMap(id =>
    ['first', 'second'].flatMap(label => ['throw', 'reject'].map(kind => `${label}-${id}-${kind}`)))];
  let comparisons = 0;
  for (const level of [0, 1, 2]) {
    const output = join(directory, `O${level}`);
    const abc = `${output}.abc`;
    execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=12',
      `--opt-level=${level}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--value-source']);
    const rows = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
    const row = rows.find(entry => entry.source_status !== 2);
    assert.ok(row?.source_complete, `O${level} ${JSON.stringify(row?.source_failure)}`);
    const recovered = await import(pathToFileURL(join(output, row.source)));
    for (const name of ['walk', 'guarded']) {
      assert.deepEqual(await observe(recovered[name], [], ''), await observe(original[name], [], ''));
      comparisons++;
      for (const fault of faults) {
        assert.deepEqual(await observe(recovered[name], entries, fault),
          await observe(original[name], entries, fault), `O${level} ${name} ${fault}`);
        comparisons++;
      }
    }
  }
  console.log(`Async await continuations: ${comparisons} behavior comparisons passed`);
  console.log(`Async loop settlements: ${await checkLoopSettlements()} behavior comparisons passed`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
