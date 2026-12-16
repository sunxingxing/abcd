// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-generator-return-capture-'));
const sources = {
  pair: 'for (const [first, second] of iterable) { yield second; }',
  projected: 'for (const [first, second] of iterable) { yield [second, first]; }',
  guarded: 'let last; for (const value of iterable) { if (last) yield last; last = value; } probe.save(last);',
  filtered: 'let last; for (const value of iterable) { if (!value) continue; if (last) yield last; last = value; } if (last) yield last;',
  skipped: 'for (const value of iterable) { if (value < 0) yield value; probe.save(value); }',
  // The two cleanup dispatches can share a distant NEXT loop backedge.
  shortJoin: 'for (const value of iterable) { if (value === 1) yield value; else yield 0; }',
  longJoin: `for (const value of iterable) {
    ${'probe.save(value);'.repeat(20)}
    if (value === 1) yield value; else yield 0;
  }`,
  longCopy: `for (const value of iterable) {
    const alias = value;
    ${'probe.save(alias);'.repeat(24)}
    if (alias === 2) yield 0; else yield alias;
  }`,
  discarded: 'for (const value of iterable) { yield value; }',
  retained: 'for (const value of iterable) { const next = yield value; probe.save(next); }',
};

function observe(run, steps, close, pairs) {
  const events = [];
  const failure = new Error('close failure');
  const thrown = new Error('injected failure');
  const returned = {caller: 'payload'};
  const probe = {save(value) { events.push(['save', value]); }};
  function* row(index) {
    try {
      events.push(['row', index]);
      yield index;
      yield index + 10;
      events.push('unexpected row advance');
    } finally {
      events.push(['row close', index]);
    }
  }
  let item = 0;
  const iterator = {
    next() {
      ++item;
      return {value: pairs ? row(item) : item, done: item > 2};
    },
    get return() {
      events.push('get close');
      if (close === 'getter throws') throw failure;
      if (close === 'absent') return undefined;
      if (close === 'non-callable') return 0;
      return function() {
        assert.equal(this, iterator);
        assert.equal(arguments.length, 0);
        events.push('call close');
        if (close === 'call throws') throw failure;
        return close === 'primitive' ? 0 : {};
      };
    },
  };
  const iterable = {[Symbol.iterator]: () => iterator};
  const generator = run(probe, iterable);
  assert.deepEqual(events, []);
  const results = [];
  for (const step of steps) {
    try {
      const result = generator[step](step === 'throw' ? thrown : step === 'return' ? returned : 17);
      results.push({...result, value: result.value === returned ? 'caller payload' : result.value});
    } catch (error) {
      results.push(error === failure ? 'close failure' : error === thrown ? 'injected failure' : error.name);
    }
  }
  return {results, events};
}

const traces = [
  ['next', 'next', 'next', 'next'],
  ['next', 'return', 'next'],
  ['next', 'throw', 'next'],
  ['next', 'next', 'return', 'next'],
  ['return', 'next'],
  ['throw', 'next'],
];

async function checkReturnEntry(abc, out, original) {
  const bytes = readFileSync(abc);
  // The pinned API 18 O0 fixture reaches its RETURN arm through JEQZ and
  // copies the test to v20. Replace its subsequent LDA v10 with STA v10.
  // That second instruction now reads the same incoming test directly.
  const lda = 0x60, sta = 0x61;
  const entry = Buffer.from([0x4f, 75, sta, 20, lda, 10, 0xfb, 0x13, 14, 0x51, 61]);
  const offset = bytes.indexOf(entry);
  assert.ok(offset >= 0 && offset === bytes.lastIndexOf(entry), 'pinned RETURN entry');
  // The initial spill is dead. A pure reload there is overwritten by
  // the following LDA before the iterator close can observe it.
  for (const slot of [10, 11]) {
    const variant = Buffer.from(bytes);
    variant[offset + 2] = lda;
    variant[offset + 3] = slot;
    const path = `${out}-reload-${slot}`;
    exportVariant(variant, path);
    const {records} = JSON.parse(readFileSync(join(path, 'manifest.json')));
    const record = records.find(item => item.source_status !== 2);
    assert.ok(record?.source_complete, JSON.stringify(record?.source_failure));
    const {run} = await import(pathToFileURL(join(path, record.source)));
    compare(run, original, path);
  }
  bytes[offset + 4] = sta;
  const modified = `${out}-additional-read`;
  exportVariant(bytes, modified);
  const {records} = JSON.parse(readFileSync(join(modified, 'manifest.json')));
  const record = records.find(item => item.source_status !== 2);
  assert.equal(record?.source_status, 3);
  assert.ok(record.source_failure?.causes.some(({domain, value}) =>
    domain === 'abcd::source::GeneratorCompletionCheck' && value === 11));
}

function exportVariant(bytes, modified) {
  const checksumOffset = 8, checksumStart = 12, modulus = 65521;
  let first = 1, second = 0;
  for (const value of bytes.subarray(checksumStart)) {
    first = (first + value) % modulus;
    second = (second + first) % modulus;
  }
  bytes.writeUInt32LE(second * 65536 + first, checksumOffset);
  writeFileSync(`${modified}.abc`, bytes);
  execFileSync(structure, [`${modified}.abc`, modified, '--workers', '8', '--debug-artifacts']);
}

function compare(run, original, out, pairs = false) {
  for (const steps of traces) for (const close of ['valid', 'absent', 'non-callable', 'primitive', 'getter throws', 'call throws']) {
    assert.deepEqual(observe(run, steps, close, pairs), observe(original, steps, close, pairs), `${out}/${steps}/${close}`);
    ++comparisons;
  }
}

let comparisons = 0;
try {
  for (const [name, body] of Object.entries(sources)) {
    const input = join(root, `${name}.js`);
    const code = `export function* run(probe, iterable) { ${body} }`;
    writeFileSync(input, code);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const out = join(root, `${name}-api${api}-O${level}`);
      const abc = `${out}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json')));
      const record = records.find(item => item.source_status !== 2);
      assert.ok(record?.source_complete, `${out} ${JSON.stringify(record?.source_failure ?? record?.source_printing)}`);
      const {run} = await import(pathToFileURL(join(out, record.source)));
      compare(run, original, out, name === 'pair' || name === 'projected');
      if (name === 'discarded' && api === 18 && level === 0) await checkReturnEntry(abc, out, original);
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(`Generator RETURN capture: ${comparisons} behavior comparisons passed`);
