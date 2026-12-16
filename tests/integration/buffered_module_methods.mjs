// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
function inspectMethods(object, count) {
  const keys = ['offset', ...Array.from({length: count}, (_, i) => 'step' + i)];
  assert.deepEqual(Object.keys(object), keys);
  const results = [];
  for (let i = 0; i < count; ++i) {
    const name = keys[i + 1];
    const entry = Object.getOwnPropertyDescriptor(object, name);
    assert.ok(entry.writable && entry.enumerable && entry.configurable);
    const method = entry.value;
    assert.equal(method.name, name);
    assert.equal(method.length, 1);
    assert.equal(method.call({offset: -30}, 1), i - 29);
    assert.throws(() => new method(0), TypeError);
    results.push(object[name](9));
  }
  return results;
}

async function checkMany(engine, compiler) {
  const scratch = mkdtempSync(join(tmpdir(), 'abcd-buffered-method-cardinality-'));
  let checked = 0;
  try {
    for (const count of [7, 27, 200, 201, 400]) for (const factory of [false, true]) {
      const methods = Array.from({length: count}, (_, i) =>
        `step${i}(value) { return this.offset + value + ${i}; }`).join(', ');
      const literal = `{offset: 10, ${methods}}`;
      const source = factory ? `export function make() { return ${literal}; }` :
        `export const table = ${literal};`;
      const label = `${factory ? 'factory' : 'module'}-${count}`;
      const input = join(scratch, label + '.js');
      writeFileSync(input, source);
      const original = await load(input);
      const expected = inspectMethods(factory ? original.make() : original.table, count);
      for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
        const output = join(scratch, `${label}-${api}-O${opt}`);
        const abc = output + '.abc';
        execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
          `--opt-level=${opt}`, `--output=${abc}`, input]);
        execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '1']);
        const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
          .find(entry => entry.source_status !== 2);
        assert.equal(record.source_status, 0, JSON.stringify({label, api, opt, record}));
        const emitted = await load(join(output, record.source));
        const object = factory ? emitted.make() : emitted.table;
        assert.deepEqual(inspectMethods(object, count), expected);
        if (factory) {
          const other = emitted.make();
          assert.notEqual(other, object);
          assert.notEqual(other.step0, object.step0);
        }
        // A swapped property owner must change observable name or behavior.
        const second = object.step1;
        object.step1 = object.step0;
        assert.throws(() => inspectMethods(object, count), assert.AssertionError);
        object.step1 = second;
        checked += count;
      }
    }
  } finally {
    rmSync(scratch, {recursive: true, force: true});
  }
  console.log(JSON.stringify({bufferedMethods: checked}));
}

async function checkObservedFiles(paths) {
  const values = [undefined, null, false, -0, NaN, 9n, 'text', Symbol('value'), {}, new Proxy({}, {})];
  let cases = 0;
  for (const path of paths) {
    const api = await load(path);
    for (const [factory, synchronous] of [[api.make, true], [api.makeAsync, false]]) {
      const initial = api.leaf;
      const first = factory(), second = factory();
      assert.notEqual(first.read, second.read);
      assert.equal(first.read.name, 'read');
      assert.equal(first.read.length, 1);
      assert.throws(() => new first.read(), TypeError);
      for (const value of values) {
        const result = first.read(value);
        assert.equal(result instanceof Promise, !synchronous);
        assert.ok(Object.is(await result, value));
        assert.ok(Object.is(await first.read.call(null, value), value));
        cases += 2;
      }
      cases += 4;
      const replacementResult = {};
      api.replace(function (input) {
        assert.equal(this, undefined);
        assert.equal(input, first);
        return replacementResult;
      });
      assert.equal(await first.read(first), replacementResult);
      assert.equal(await second.read(first), replacementResult);
      const fault = {};
      api.replace(() => { throw fault; });
      const isFault = value => value === fault;
      if (synchronous) assert.throws(() => first.read(), isFault);
      else await assert.rejects(first.read(), isFault);
      api.replace(initial);
      cases += 3;
    }
  }
  console.log(JSON.stringify({cases, decompiled: paths.length > 1}));
}

const [mode, engine, compiler] = process.argv.slice(2);
if (mode === '--compile-many') await checkMany(engine, compiler);
else await checkObservedFiles(process.argv.slice(2));
