// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, output] = process.argv.slice(2);
mkdirSync(output, {recursive: true});
const root = mkdtempSync(join(output, 'dynamic-generator-members-'));
const asModule = text => import(`data:text/javascript;base64,${Buffer.from(text).toString('base64')}`);
const computed = `export const key = Symbol();
export class Example {
  constructor(n) { this.n = n; }
  *[key](amount) { yield this.n + amount; return this.n; }
}`;
const privateField = `export class Example {
  #n = 5;
  *[Symbol.iterator]() { yield this.#n; this.#n++; yield this.#n; }
}`;
const fixtures = {
  computed,
  privateField,
  ordinary: computed.replace('*[key](amount) { yield this.n + amount; return this.n; }',
    '[key](amount) { return this.n + amount; }'),
  asynchronous: computed.replace('*[key](amount) { yield this.n + amount; return this.n; }',
    'async *[key](amount) { yield this.n + (await amount); return this.n; }'),
};

function observe({Example, key = Symbol.iterator}, name, command) {
  const instance = new Example(12);
  const descriptor = Object.getOwnPropertyDescriptor(Example.prototype, key);
  const method = descriptor.value;
  const events = [];
  const argument = {valueOf() { events.push('argument'); return 4; }};
  const result = [method.name, method.length, descriptor.enumerable, descriptor.writable, descriptor.configurable];
  if (name === 'ordinary') return {result, value: Reflect.apply(method, instance, [argument]), events};
  const value = Reflect.apply(method, instance, [argument]);
  result.push(Object.getPrototypeOf(method) === Object.getPrototypeOf(function* () {}));
  result.push(Object.getPrototypeOf(value) === method.prototype);
  assert.deepEqual(events, []);
  const transitions = [value.next()];
  const request = {};
  try {
    const transition = value[command](request);
    transitions.push(transition.value === request ? {...transition, value: 'request'} : transition);
  } catch (error) {
    assert.equal(error, request);
    transitions.push('original-throw');
  }
  transitions.push(value.next(), value.next());
  if (name === 'privateField') {
    const inaccessible = Reflect.apply(method, {}, []);
    assert.throws(() => inaccessible.next(), TypeError);
    transitions.push([...instance]);
  }
  return {result, transitions, events, finalValue: instance.n};
}

try {
  for (const [name, text] of Object.entries(fixtures)) {
    const source = join(root, `${name}.js`);
    writeFileSync(source, text);
    const original = await asModule(text);
    for (const level of [0, 1, 2]) {
      const label = `${name}-O${level}`;
      const abc = join(root, `${label}.abc`);
      const destination = join(root, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--record-name=${name}`, `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(engine, [abc, destination, '--workers', '8', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(destination, 'manifest.json'), 'utf8'));
      const records = manifest.records.filter(record => record.source_status !== 2);
      assert.equal(records.length, 1, label);
      const [record] = records;
      if (name === 'asynchronous') {
        assert.equal(record.source_status, 3, label);
        assert.deepEqual(record.source_causes, [{domain: 'abcd::source::ClassContextError', value: 0}], label);
        continue;
      }
      assert.equal(record.source_complete, true, `${label} ${JSON.stringify(record)}`);
      const actual = await asModule(readFileSync(join(destination, record.source)));
      for (const command of ['next', 'return', 'throw'])
        assert.deepEqual(observe(actual, name, command), observe(original, name, command), `${label}/${command}`);
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
