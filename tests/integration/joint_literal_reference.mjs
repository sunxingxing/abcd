// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-joint-literal-reference-'));
const image = Symbol('image');
const source = `export function run(value, image, title, sink, C) {
  return sink.push({image, content: JSON.stringify(new C(
    Number(value[1]) || 0, Number(value[0]) || 0, title?.[0] ?? '', title?.[1] ?? ''))});
}`;

function observe(run, numeric, title, failAt) {
  const effects = [];
  const fault = new Error('sentinel');
  const step = (name, value) => {
    effects.push(name);
    if (name === failAt) throw fault;
    return value;
  };
  const sink = {get push() {
    return step('push-get', function (argument) {
      assert.equal(this, sink);
      return step('push-call', argument);
    });
  }};
  const values = Object.fromEntries([0, 1].map(i => [i, {
    [Symbol.toPrimitive]() { return step(`numeric-${i}`, numeric ? `${i + 1}` : 'NaN'); },
  }]));
  for (const i of [0, 1]) {
    const value = values[i];
    Object.defineProperty(values, i, {get() {
      Object.defineProperty(sink, 'push', {configurable: true,
        value() { throw new Error('used the replacement push'); }});
      return step(`value-${i}`, value);
    }});
  }
  const titles = title === null ? null : {
    get 0() { return step('title-0', title[0]); },
    get 1() { return step('title-1', title[1]); },
  };
  const originalJSON = globalThis.JSON;
  const serializer = {get stringify() {
    return step('stringify-get', function (argument) {
      assert.equal(this, serializer);
      return step('stringify-call', originalJSON.stringify(argument));
    });
  }};
  function Constructor(...args) {
    assert.equal(new.target, Constructor);
    step('construct');
    this.args = args;
  }
  globalThis.JSON = serializer;
  try {
    return {value: run(values, image, titles, sink, Constructor), effects};
  } catch (error) {
    assert.equal(error, fault);
    return {threw: true, effects};
  } finally {
    globalThis.JSON = originalJSON;
  }
}

try {
  const input = join(root, 'joint.mjs');
  writeFileSync(input, source);
  const {run: original} = await import(pathToFileURL(input));
  for (const opt of [0, 2]) {
    const abc = join(root, `joint-O${opt}.abc`);
    const out = join(root, `joint-O${opt}`);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=14',
      `--opt-level=${opt}`, '--record-name=joint', '--source-file=joint.js', `--output=${abc}`, input]);
    execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record?.source_status, 0, `O${opt} ${JSON.stringify(record)}`);
    const {run} = await import(pathToFileURL(join(out, record.source)));
    for (const numeric of [false, true]) for (const title of [null, ['', false], [undefined, null], ['a', 'b']]) {
      for (const fault of [null, 'push-get', 'stringify-get', 'value-0', 'value-1', 'numeric-0', 'numeric-1',
        'title-0', 'title-1', 'construct', 'stringify-call', 'push-call']) {
        assert.deepEqual(observe(run, numeric, title, fault), observe(original, numeric, title, fault),
          `O${opt}, numeric=${numeric}, fault=${fault}`);
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
