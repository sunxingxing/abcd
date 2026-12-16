// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync, spawnSync} from 'node:child_process';
import {existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [decompiler, compiler, buildDirectory] = process.argv.slice(2);
const root = mkdtempSync(join(buildDirectory, 'abcd-shared-array-operands-'));
const retained = {
  selectedReceiver: 'return [...input, (input.target ?? input).read()];',
  chainReceiver: 'return [...input, [2, (input.target?.child?.next ?? input).read()]];',
  nestedReceiver: 'return [...input, [1, (input.target ?? input)[input.key]()]];',
  explicitReceiver: 'return [...input, (input.target ?? input).read.call(input.other)];',
  increment: 'let n = 1; const a = [++n, input.length, ...input]; return [a, ++n];',
  copy: 'let n = 1; const a = [++n, input.length, ...input]; const saved = n; return [a, saved];',
  repeated: 'let n = 1; const a = [++n, n, ...input]; return [a, n];',
  decrement: 'let n = 4; const a = [--n, input.length, ...input]; return [a, --n];',
};
const other = {
  afterGetter: 'let n = 1; const a = [input.length, ++n, ...input]; return [a, ++n];',
  afterSpread: 'let n = 1; const a = [...input, ++n]; return [a, ++n];',
  coercion: 'let n = input.number; const a = [++n, input.length, ...input]; return [a, ++n];',
  catchState: `let n = 1;
    try { const a = [++n, input.length, ...input]; return [a, ++n]; }
    catch (error) { return [error, n]; }`,
};

function observe(run, values, fault, number) {
  const events = [];
  const marker = {};
  function event(label) {
    events.push(label);
    if (fault === label) throw marker;
  }
  function receiver(label) {
    return {
      label,
      get child() { event('child'); return {next: this}; },
      get read() {
        event('lookup');
        return function () { event('call'); return this.label; };
      },
    };
  }
  const input = {
    other: receiver('other'),
    get target() { event('target'); return values.length ? receiver('selected') : null; },
    get key() { event('key'); return 'read'; },
    get number() { event('number'); return {valueOf() { event('coercion'); return number; }}; },
    get length() { event('length'); return -0; },
    get [Symbol.iterator]() {
      event('iterator lookup');
      return function () {
        assert.equal(this, input);
        event('iterator call');
        let index = 0;
        return {next() {
          event('next');
          if (index === values.length) return {done: true};
          const value = values[index++];
          return {get value() { event('value'); return value; }};
        }};
      };
    },
  };
  Object.setPrototypeOf(input, receiver('fallback'));
  try {
    const result = run(input);
    if (result[0] === marker) result[0] = 'caught marker';
    return {events, result};
  } catch (error) {
    if (error !== marker) throw error;
    return {events, thrown: true};
  }
}

let comparisons = 0;
try {
  for (const [name, body] of Object.entries({...retained, ...other})) {
    const originalText = `export function example(input) { ${body} }\n`;
    const original = (await import('data:text/javascript,' + encodeURIComponent(originalText))).example;
    const source = join(root, name + '.js');
    writeFileSync(source, originalText);
    for (const api of [18, 24]) for (const level of [0, 2]) {
      const label = `${name}-${api}-O${level}`;
      const output = join(root, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, source]);
      const exported = spawnSync(decompiler, ['d', abc, '-o', output, '--workers', '8', '--debug-artifacts']);
      assert.ifError(exported.error);
      const manifest = join(output, 'manifest.json');
      assert.ok(existsSync(manifest), `${label}: ${exported.stderr}`);
      const {records} = JSON.parse(readFileSync(manifest, 'utf8'));
      const record = records.find(record => record.source_status !== 2);
      assert.ok(record, label);
      if (!record.source_complete) {
        assert.ok(!Object.hasOwn(retained, name), `${label}: ${JSON.stringify(record.source_failure)}`);
        assert.ok(record.source_failure || record.source_omitted_members?.length, label);
        continue;
      }
      assert.equal(exported.status, 0, label);
      const recovered = (await import(pathToFileURL(join(output, record.source)))).example;
      for (const values of [[], [null, -0, 1n, undefined]]) for (const number of [2, 2n]) {
        for (const fault of [null, 'number', 'coercion', 'length', 'iterator lookup', 'iterator call', 'next', 'value',
                             'target', 'child', 'key', 'lookup', 'call']) {
          assert.deepEqual(observe(recovered, values, fault, number), observe(original, values, fault, number), label);
          ++comparisons;
        }
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(`${comparisons} shared array operand behavior comparisons passed.`);
