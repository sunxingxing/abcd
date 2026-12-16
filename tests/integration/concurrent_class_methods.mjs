// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, probe, compiler] = process.argv.slice(2);
const dir = mkdtempSync(join(tmpdir(), 'abcd-concurrent-class-'));
const directive = '"use concurrent";';
const cases = [
  {
    name: 'requests',
    source: `import { transform } from "./dependency.mjs";
export class Worker {
  run(value) { ${directive} return transform(value) + this.offset; }
  static async awaited(value) { ${directive} return transform(await value); }
}`,
    methods: [
      {name: 'awaited', async: true, requests: ['./dependency.mjs']},
      {name: 'run', async: false, requests: ['./dependency.mjs']},
    ],
  },
  {
    name: 'inheritance',
    source: `export class Base { run(value) { return this.offset + value; } }
export class Worker extends Base {
  run(value) { ${directive} return super.run(value) + 1; }
}`,
    methods: [{name: 'run', async: false, requests: []}],
  },
];

function run(binary, args) {
  return execFileSync(binary, args, {encoding: 'utf8', timeout: 60_000});
}

function inspect(abc, expected) {
  const functions = JSON.parse(run(probe, [abc])).flatMap(record => record.functions);
  functions.sort((a, b) => a.name.localeCompare(b.name));
  const methods = functions.map(method => {
    assert.equal(method.kind, 7);
    assert.equal(method.sendable, false);
    assert.equal(method.annotation_present, true);
    assert.equal(method.completion_verified, true);
    return {name: method.name, async: method.async_protocol ?? false, requests: method.requests};
  });
  assert.deepEqual(methods, expected);
}

async function checkSource(path, entry) {
  const {Worker} = await import(pathToFileURL(path));
  const worker = new Worker();
  worker.offset = 9;
  const run = Object.getOwnPropertyDescriptor(Worker.prototype, 'run').value;
  assert.equal(Object.hasOwn(Worker, 'run'), false);
  assert.equal(run.name, 'run');
  assert.equal(Object.hasOwn(run, 'prototype'), false);
  assert.equal(worker.run(4), entry.name === 'requests' ? 17 : 14);
  assert.equal(run.call({offset: 20}, 4), entry.name === 'requests' ? 28 : 25);
  if (entry.name === 'requests') {
    const awaited = Object.getOwnPropertyDescriptor(Worker, 'awaited').value;
    assert.equal(Object.hasOwn(Worker.prototype, 'awaited'), false);
    assert.equal(await awaited(Promise.resolve(4)), 8);
    const error = new Error('input rejection');
    await assert.rejects(awaited(Promise.reject(error)), caught => caught === error);
  }
}

try {
  writeFileSync(join(dir, 'dependency.mjs'), 'export function transform(value) { return value * 2; }');
  for (const entry of cases) {
    for (const api of [18, 24]) {
      for (const level of [0, 1, 2]) {
        const stem = join(dir, `${entry.name}-${api}-${level}`);
        const original = stem + '.mjs';
        const abc = stem + '.abc';
        const emitted = stem + '-emitted.mjs';
        const rebuilt = stem + '-emitted.abc';
        const compile = (source, output) => run(compiler, ['--extension=js', '--module', '--merge-abc',
          `--target-api-version=${api}`, `--opt-level=${level}`, '--record-name=concurrentClass',
          `--output=${output}`, source]);

        writeFileSync(original, entry.source);
        compile(original, abc);
        inspect(abc, entry.methods);
        await checkSource(original, entry);

        run(structure, [abc, stem, '--workers', '8', '--debug-artifacts']);
        const {records} = JSON.parse(readFileSync(join(stem, 'manifest.json')));
        const record = records.find(row => row.source_status !== 2);
        assert.equal(record.source_status, 0, JSON.stringify(record));
        const source = readFileSync(join(stem, record.source), 'utf8');
        assert.equal(source.split(directive).length - 1, entry.methods.length);
        writeFileSync(emitted, source);
        compile(emitted, rebuilt);
        inspect(rebuilt, entry.methods);
        await checkSource(emitted, entry);

        const ordinary = stem + '-ordinary.mjs';
        const ordinaryAbc = stem + '-ordinary.abc';
        writeFileSync(ordinary, entry.source.replaceAll(directive, ''));
        compile(ordinary, ordinaryAbc);
        inspect(ordinaryAbc, []);
      }
    }
  }
} finally {
  rmSync(dir, {recursive: true, force: true});
}
