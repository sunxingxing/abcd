// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'constructor-arrow-'));
try {
  for (const count of [0, 3, 200, 201, 257, 514]) {
    const values = Array.from({length: count}, (_, i) => 9 + i * 3);
    for (const opt of [0, 1, 2]) {
      const output = join(root, 'arity' + count + 'opt' + opt);
      const input = output + '.js';
      writeFileSync(input, `
        export class Base { constructor(...values) { this.values = values; } }
        export class Child extends Base {
          constructor() {
            const start = () => super(${values.join(',')});
            start();
          }
        }`);
      execFileSync(compiler, ['--extension=js', '--merge-abc', '--module', '--target-api-version=18',
        '--opt-level=' + opt, '--output=' + output + '.abc', input]);
      execFileSync(structure, [output + '.abc', output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record.source_complete, JSON.stringify(record.source_failure));
      const {Child} = await import(pathToFileURL(join(output, record.source)));
      assert.deepEqual(new Child().values, values);
      const events = [];
      const replacement = {};
      Object.setPrototypeOf(Child, function(...args) {
        events.push([new.target, args]);
        return replacement;
      });
      assert.equal(new Child(), replacement);
      assert.deepEqual(events, [[Child, values]]);
      const failure = new Error();
      Object.setPrototypeOf(Child, function() { throw failure; });
      assert.throws(() => new Child(), error => error === failure);
    }
  }
  // No single direct call represents these effects. Retain the refusal until
  // the lexical form itself can be proved and printed.
  for (const [name, body] of Object.entries({
    escape: 'globalThis.save = start; start();',
    twice: 'start(); start();',
    caught: 'try { start(); } catch { return {}; }',
    argument: 'start();',
    effect: 'start();',
  })) {
    const output = join(root, name);
    const input = output + '.js';
    const invoke = name === 'effect' ? '{ super(1); globalThis.note(); }' :
      name === 'argument' ? 'super(globalThis.read())' : 'super(1)';
    writeFileSync(input, `class Base {} export class Child extends Base {
      constructor() { const start = () => ${invoke}; ${body} }
    }`);
    execFileSync(compiler, ['--extension=js', '--merge-abc', '--module', '--target-api-version=18',
      '--opt-level=0', '--output=' + output + '.abc', input]);
    try {
      execFileSync(structure, [output + '.abc', output, '--debug-artifacts', '--workers', '8']);
    } catch (error) {
      assert.equal(error.status, 3);
    }
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record.source_status, 3, name);
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
