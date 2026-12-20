// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const fixtures = {
  pattern: 'export function probe({value}, list = [], ...tail) { return [[value, list], tail]; }',
  renamed: 'export function probe({value: n}, opts = {}, ...tail) { return [[n, opts], tail]; }',
  ordinary: `export function probe(root, a = 5, b = 6, ...tail) {
    return [[a, b], tail];
  }`,
  closure: `export function probe(root, value = root.value, ...tail) {
    return () => [value, tail];
  }`,
  classMethod: `export class Probe {
    probe(root, value = root.create(), ...tail) { return [value, tail]; }
  }`,
  constructor: `export class Probe {
    constructor(root, value = 5, ...tail) { this.result = [value, tail]; }
  }`,
  arrow: 'export const probe = (root, value = 5, ...tail) => [value, tail];',
  aggregate: 'export function probe(root, value = [], ...tail) { return [value, tail]; }',
  asynchronous: `export async function probe(root, value = 5, ...tail) {
    return [value, tail];
  }`,
  phased: `export function probe(root, value = 5, ...tail) {
    try { return root.read(value, tail); } catch (error) { return [error, tail]; }
  }`,
};

async function observe(module, name, supplied, fault) {
  const events = [];
  const thrown = new Error('observable failure');
  const marker = {};
  const root = {
    get value() {
      events.push('get');
      if (fault === 'initializer') throw thrown;
      return 10;
    },
    create() {
      assert.equal(this, root);
      return this.value;
    },
    read(value, tail) {
      assert.equal(this, root);
      events.push('body');
      if (fault === 'body') throw thrown;
      return [value, tail];
    },
  };
  const extra = supplied.length > (name === 'ordinary' ? 2 : 1);
  const args = [root, ...supplied, ...(extra ? [marker, undefined] : [])];
  const receiver = name === 'classMethod' ? new module.Probe() : undefined;
  const fn = name === 'constructor' ? module.Probe : receiver?.probe ?? module.probe;
  assert.equal(fn.length, 1);
  const call = async () => {
    if (name === 'constructor') return Reflect.construct(fn, args).result;
    const result = await Reflect.apply(fn, receiver, args);
    return name === 'closure' ? result() : result;
  };
  try {
    const [value, tail] = await call();
    const [secondValue, secondTail] = await call();
    assert.notEqual(tail, secondTail);
    if (extra) assert.equal(tail.at(-2), marker);
    if (name === 'aggregate' && supplied[0] === undefined) {
      assert.notEqual(value, secondValue);
      assert.notEqual(value, tail);
    }
    return {value: value === thrown ? 'caught' : value, tail, events};
  } catch (error) {
    assert.equal(error, thrown);
    assert.equal(fault, 'initializer');
    return {threw: true, events};
  }
}

const scratch = mkdtempSync(join(tmpdir(), 'abcd-default-rest-'));
let compared = 0;
try {
  for (const [name, source] of Object.entries(fixtures)) {
    const input = join(scratch, name + '.js');
    writeFileSync(input, source);
    const expected = await import('data:text/javascript,' + encodeURIComponent(source));
    for (const level of [0, 1, 2]) {
      const out = join(scratch, `${name}-O${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [out + '.abc', out, '--value-source', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(item => item.source_status !== 2);
      assert.equal(record.source_complete, true, `${name}/O${level} ${JSON.stringify(record)}`);
      const actual = await import(pathToFileURL(join(out, record.source)));
      const cases = [[[], null], [[undefined], null], [[null, 'x', 0], null]];
      if (name === 'closure' || name === 'classMethod')
        cases.push([[], 'initializer'], [[null, 'x'], 'initializer']);
      if (name === 'pattern' || name === 'renamed') {
        assert.throws(() => actual.probe(null, 1, 2), TypeError);
        cases.push([[], 'initializer']);
      }
      if (name === 'phased') cases.push([[undefined, 'x'], 'body']);
      for (const [args, fault] of cases) {
        assert.deepEqual(await observe(actual, name, args, fault),
          await observe(expected, name, args, fault), `${name}/O${level}/${fault}`);
        compared++;
      }
    }
  }
  // DEFINEFUNC encodes reflected length in one byte. COPYRESTARGS
  // independently records the first rest argument, including wide slots.
  for (const count of [200, 201, 255, 256, 259, 512]) {
    const names = Array.from({length: count}, (_, i) => 'p' + i);
    const input = join(scratch, 'arity.js');
    writeFileSync(input, `export function collect(${names.join(',')}, ...tail) {
      return [p0, p${count - 1}, tail];
    }`);
    for (const level of [0, 1]) {
      const out = join(scratch, `arity-${count}-O${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [out + '.abc', out, '--value-source', '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(item => item.source_status !== 2);
      assert.equal(record.source_complete, true, JSON.stringify(record));
      const {collect} = await import(pathToFileURL(join(out, record.source)));
      assert.equal(collect.length, count % 256);
      assert.deepEqual(collect(), [undefined, undefined, []]);
      assert.deepEqual(collect(...names, null, 9), [names[0], names.at(-1), [null, 9]]);
      compared += 2;
    }
  }
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
console.log(`${compared} default and rest parameter behavior comparisons`);
