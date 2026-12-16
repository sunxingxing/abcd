// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, compiler, disassemble] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-ark-class-literal-names-'));
const source = `export class Example {
  run(value) { return value; }
  await(value) { return value; }
  return(value) { return value; }
  ; yield(value) { return value; }
  "dot.name"(value) { return value; }
  "plain"(value) { return value; }
  "class"(value) { return value; }
  static "two words"(value) { return value; }
  static static(value) { return value; }
}`;
const expected = [['run', 'run', 1], ['await', 'await', 1], ['return', 'return', 1], ['yield', 'yield', 1],
  ['dot.name', '', 1], ['plain', '', 1], ['class', '', 1], ['two words', '', 1], ['static', 'static', 1]];

function compile(input, output, api, optimization, extension) {
  execFileSync(compiler, ['--module', '--merge-abc', `--extension=${extension}`,
    `--target-api-version=${api}`, `--opt-level=${optimization}`, `--output=${output}`, input]);
}

function members(abc) {
  const assembly = abc + '.pa';
  execFileSync(disassemble, [abc, assembly]);
  // The first occurrence is the literal array table. The class instruction
  // later repeats the same slots. Method IDs may change across compilers.
  const buffer = readFileSync(assembly, 'utf8').split('\n').find(line =>
    line.includes('string:"dot.name", method:'));
  assert.ok(buffer, abc);
  assert.match(buffer, /i32:7,/);  // Seven prototype slots, two static slots.
  return Array.from(buffer.matchAll(/string:"([^"]*)", method:([^,]+), method_affiliate:(\d+)/g),
    ([, key, encoded, length]) => [key, encoded.startsWith('#') ?
      encoded.slice(encoded.lastIndexOf('#') + 1).split('^')[0] : encoded, Number(length)]);
}

try {
  const input = join(root, 'original.js');
  writeFileSync(input, source);
  for (const api of [12, 18]) for (const optimization of [0, 1, 2]) {
    const output = join(root, `api${api}-O${optimization}`);
    const original = output + '.abc';
    compile(input, original, api, optimization, 'js');
    assert.deepEqual(members(original), expected);
    execFileSync(structure, [original, output, '--value-source']);
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = manifest.records.find(entry => entry.source_status !== 2);
    assert.ok(record?.source_complete, JSON.stringify(record?.source_failure));
    assert.equal(record.source_language, 'arkts');
    assert.match(record.source, /\.ets$/);
    const rebuilt = output + '-rebuilt.abc';
    compile(join(output, record.source), rebuilt, api, optimization, 'ts');
    assert.deepEqual(members(rebuilt), expected);
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
