// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-field-closures-'));
const cases = [
  ['static', 'static', `
    export class Fields {
      static first = globalThis.fieldEvent(1);
      static read = value => value + 3;
      static twice = function(value) { return value * 2; };
      static last = globalThis.fieldEvent(2);
    }
  `],
  ['nested-static', 'static', `
    export class Unrelated { static value = 1; }
    export class Fields {
      static first = globalThis.fieldEvent(1);
      static read = (() => {
        let offset = 3;
        return value => value + offset;
      })();
      static twice = function(value) { return value * 2; };
      static last = globalThis.fieldEvent(2);
    }
  `],
  ['instance', 'instance', `
    let offset = 3;
    export function setOffset(value) { offset = value; }
    export class Fields {
      first = globalThis.fieldEvent(1);
      read = value => value + offset;
      twice = function(value) { return value * this.first; };
      last = globalThis.fieldEvent(2);
    }
  `],
];

async function observe(url, kind, stop) {
  const events = [];
  const marker = new Error('field initialization');
  globalThis.fieldEvent = value => {
    events.push(value);
    if (value === stop) throw marker;
    return value;
  };
  try {
    const {Fields, setOffset} = await import(url);
    const first = kind === 'instance' ? new Fields() : Fields;
    const second = kind === 'instance' ? new Fields() : Fields;
    const keys = kind === 'instance' ? Object.keys(first) : Object.keys(Fields);
    const descriptor = Object.getOwnPropertyDescriptor(first, 'read');
    const read = first.read;
    const values = [first.first, first.last, read(4), first.twice(4)];
    if (setOffset) {
      setOffset(8);
      values.push(read(4), second.read(4));
    }
    return {events, keys, values,
      descriptor: [read.name, read.length, descriptor.enumerable, descriptor.writable, descriptor.configurable],
      sameClosure: read === second.read};
  } catch (error) {
    if (error !== marker) throw error;
    return {events, threw: true};
  } finally {
    delete globalThis.fieldEvent;
  }
}

try {
  let comparisons = 0;
  for (const [name, kind, source] of cases) {
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    for (const api of [12, 24]) for (const level of [0, 1, 2]) {
      const label = `${name}-API${api}-O${level}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete && record.method_positions && record.entry_positions,
        `${label} ${JSON.stringify(record)}`);
      for (const stop of [0, 1, 2]) {
        const expected = `data:text/javascript,${encodeURIComponent(source)}#${label}-${stop}`;
        const actual = pathToFileURL(join(output, record.source));
        actual.searchParams.set('stop', stop);
        assert.deepEqual(await observe(actual.href, kind, stop), await observe(expected, kind, stop), label);
        comparisons++;
      }
    }
  }
  console.log(`Class field closures: ${comparisons} behavior comparisons passed`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
