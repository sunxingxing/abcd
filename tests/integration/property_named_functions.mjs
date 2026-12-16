// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-property-function-names-'));
const code = `export class Mapping {
  static values = {
    ["modifiedDate"]: function (item) { return [this, item]; },
    ["__proto__"]: item => item + 1,
  };
  static mapping() { return Mapping.values; }
}
export function make(key) {
  return { [key]: function (item) { return [this, item]; } };
}`;

function names(object, item) {
  return Reflect.ownKeys(object).map(key => {
    const descriptor = Object.getOwnPropertyDescriptor(object, key);
    const callback = descriptor.value;
    const name = Object.getOwnPropertyDescriptor(callback, 'name');
    const value = object[key](item);
    return {
      key: typeof key === 'symbol' ? key.description : key,
      name,
      descriptor: [descriptor.enumerable, descriptor.writable, descriptor.configurable],
      length: callback.length,
      result: Array.isArray(value) ? [value[0] === object, value[1]] : value,
    };
  });
}

function observe(module, behavior, item) {
  const trace = [];
  const marker = new RangeError('key conversion');
  const objectKey = {[Symbol.toPrimitive](hint) {
    trace.push(hint);
    if (behavior === 'throw') throw marker;
    return 'modifiedDate';
  }};
  const key = behavior === 'symbol' ? Symbol('tag') : behavior === 'empty symbol' ? Symbol() :
    behavior === 'object' || behavior === 'throw' ? objectKey : behavior;
  const mapping = module.Mapping.mapping();
  const result = {trace, fields: names(mapping, item), ordinaryPrototype: Object.getPrototypeOf(mapping) === Object.prototype};
  try {
    const first = module.make(key), second = module.make(key);
    result.dynamic = names(first, item);
    result.fresh = first !== second && first[Reflect.ownKeys(first)[0]] !== second[Reflect.ownKeys(second)[0]];
  } catch (error) {
    assert.equal(error, marker);
    result.threw = true;
  }
  return result;
}

try {
  const source = join(directory, 'property_functions.js');
  writeFileSync(source, code);
  const original = await import('data:text/javascript,' + encodeURIComponent(code));
  let comparisons = 0;
  for (const api of [12, 18]) for (const opt of [0, 1, 2]) {
    const label = `api${api}-O${opt}`;
    const output = join(directory, label), abc = `${output}.abc`;
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
      `--opt-level=${opt}`, `--output=${abc}`, source]);
    execFileSync(structure, [abc, output, '--debug-artifacts']);
    const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
    const record = records.find(entry => entry.source_status !== 2);
    assert.ok(record?.source_complete, `${label} ${JSON.stringify(record)}`);
    const emitted = await import(pathToFileURL(join(output, record.source)));
    for (const behavior of ['modifiedDate', '__proto__', 'value', 'symbol', 'empty symbol', 'object', 'throw']) {
      for (const item of [0, 42, undefined]) {
        assert.deepEqual(observe(emitted, behavior, item), observe(original, behavior, item), `${label} ${behavior} ${item}`);
        ++comparisons;
      }
    }
  }
  console.log(`${comparisons} native property function name comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
