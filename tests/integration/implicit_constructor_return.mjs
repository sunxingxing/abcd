// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const asModule = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
const source = `class Parent {
  constructor(log, mode) {
    log.push("super");
    if (mode === 2) throw new Error("parent");
    this.base = 5;
  }
}
class Child extends Parent {
  constructor(log, mode) {
    try {
      super(log, mode);
      if (mode === 0) {
        log.push("early");
        return;
      }
      this.derived = 9;
      if (mode === 3) throw new Error("body");
      log.push("late");
    } catch (error) {
      log.push(error.message);
    }
  }
}
export function run(log, mode) {
  const result = new Child(log, mode);
  return [result.base, result.derived];
}`;

function observe(run, mode) {
  const log = [];
  try {
    return {log, value: run(log, mode)};
  } catch (error) {
    return {log, failed: error.name};
  }
}

const expected = [
  {log: ['super', 'early'], value: [5, undefined]},
  {log: ['super', 'late'], value: [5, 9]},
  {log: ['super', 'parent'], failed: 'ReferenceError'},
  {log: ['super', 'body'], value: [5, 9]},
];

// On the failed-parent path, incorrectly lowering the bare completion check
// as a protected read causes the same catch to observe a new error.
function protectedReceiverRead() {
  const log = [];
  class Throws { constructor() { throw new TypeError('parent'); } }
  class Child extends Throws {
    constructor() {
      try { super(); } catch (e) { log.push(e.message); }
      try { return this; } catch (e) { log.push(e.name); return {}; }
    }
  }
  new Child();
  return log;
}
assert.deepEqual(protectedReceiverRead(), ['parent', 'ReferenceError']);

const directory = mkdtempSync(join(process.cwd(), 'abcd-constructor-return-'));
try {
  const {run: original} = await asModule(source);
  const input = join(directory, 'return.js');
  writeFileSync(input, source);
  for (const opt of [0, 2]) {
    const output = join(directory, `O${opt}`);
    const abc = `${output}.abc`;
    execFileSync(compiler, ['--module', '--merge-abc', `--opt-level=${opt}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record));
    const text = readFileSync(join(output, record.source), 'utf8');
    assert.match(text, /\breturn;/);
    const recoveredFile = join(output, 'recovered.js');
    // This SDK parser requires an identifier in the export alias. Compile a
    // copy with only that name spelling changed. Node executes the raw output.
    writeFileSync(recoveredFile, text.replace(/^(export \{ \S+ as )"run"( \};)$/m, '$1run$2'));
    execFileSync(compiler, ['--module', '--merge-abc', `--opt-level=${opt}`,
      `--output=${output}.roundtrip.abc`, recoveredFile]);
    const {run: recovered} = await asModule(text);
    for (const [mode, outcome] of expected.entries()) {
      assert.deepEqual(observe(original, mode), outcome, `original ${mode}`);
      assert.deepEqual(observe(recovered, mode), outcome, `O${opt} mode ${mode}`);
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
