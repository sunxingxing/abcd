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
  for (const opt of [0, 1, 2]) {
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
  // On the defined arm, construction completes without a receiver. The
  // undefined arm must still run super or fail the original receiver check.
  for (const test of ['result !== undefined', 'result', 'skip']) {
    const code = `class Base {
      constructor(log, fail) {
        log.push("base");
        if (fail) throw new RangeError();
      }
    }
    export class Choice extends Base {
      constructor(pick, log, skip, fail) {
        try {
          const result = pick(arguments);
          if (${test}) return result;
          super(log, fail);
          this.ready = true;
        } catch (error) { throw error; }
      }
    }`;
    const original = (await asModule(code)).Choice;
    const file = join(directory, 'choice.js');
    writeFileSync(file, code);
    for (const opt of [0, 1, 2]) {
      const output = join(mkdtempSync(join(directory, 'choice-')), 'out');
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, file]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, JSON.stringify(record));
      const recovered = (await asModule(readFileSync(join(output, record.source), 'utf8'))).Choice;
      const failure = {};
      for (const value of [{}, () => {}, null, 0, 1, undefined, failure]) {
        for (const skip of [false, true]) for (const fail of [false, true]) {
          function run(Choice) {
            const events = [];
            const pick = args => {
              events.push(args.length);
              if (value === failure) throw failure;
              return value;
            };
            try {
              const instance = new Choice(pick, events, skip, fail);
              return [events, instance === value, instance.ready];
            } catch (error) {
              return [events, error === failure ? 'pick' : error.name];
            }
          }
          assert.deepEqual(run(recovered), run(original), `${test} O${opt}`);
        }
      }
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
