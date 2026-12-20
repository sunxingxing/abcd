// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const source = `
export function fixed() {
  return { __proto__: null, a: 7, get value() { return this.a; } };
}
export function ordered(read) {
  return {
    first: read("first"),
    __proto__: read("proto"),
    get value() { return this.inherited + this.first; },
    last: read("last"),
  };
}
export function ownProto(value) {
  return { __proto__: null, get __proto__() { return value; } };
}
`;

const original = await import('data:text/javascript,' + encodeURIComponent(source));
function observe(run, proto, fail) {
  const trace = [];
  const thrown = {};
  const read = label => {
    trace.push(label);
    if (label === fail) throw thrown;
    if (label === 'proto') return proto;
    return label === 'first' ? 2 : 9;
  };
  try {
    const value = run(read);
    const descriptor = Object.getOwnPropertyDescriptor(value, 'value');
    return {
      trace, keys: Reflect.ownKeys(value), proto: Object.getPrototypeOf(value),
      first: value.first, last: value.last, value: value.value,
      getter: [descriptor.get.name, descriptor.get.length, descriptor.enumerable, descriptor.configurable],
    };
  } catch (error) {
    return {trace, error: error === thrown ? 'input error' : error.name};
  }
}


async function checkComputedDefinitions(dir) {
  const program = `
    export function assemble(base, key, rest) {
      return {__proto__: base, [key]: 23, get total() { return this.cost; }, ...rest};
    }
    export function plain(key) {
      return {[key]: 17, get answer() { return 42; }};
    }
    export function assign(base, key) {
      const item = {__proto__: base};
      item[key] = 23;
      return item;
    }
  `;
  const input = join(dir, 'definitions.js');
  writeFileSync(input, program);
  const reference = await import('data:text/javascript,' + encodeURIComponent(program));
  const observeDefinition = (module, key) => {
    const trace = [];
    const parent = {set rate(x) { trace.push(x); }};
    const computed = {[Symbol.toPrimitive](hint) {
      trace.push(hint);
      if (key === null) throw new RangeError();
      return key;
    }};
    const rest = {get cost() { trace.push('cost'); return 3; }};
    try {
      const item = module.assemble(parent, computed, rest);
      const plain = module.plain(computed);
      const assigned = module.assign(parent, computed);
      return {trace, keys: Reflect.ownKeys(item), proto: Object.getPrototypeOf(item) === parent,
        descriptor: Object.getOwnPropertyDescriptor(item, key), total: item.total,
        plain: plain[key], assigned: Object.hasOwn(assigned, key)};
    } catch (error) {
      if (key !== null || !(error instanceof RangeError)) throw error;
      return {trace, error: error.name};
    }
  };
  for (const api of [9, 10, 11, 18]) for (const level of [0, 1, 2]) {
    const name = 'definitions-' + api + '-' + level;
    const abc = join(dir, name + '.abc');
    const output = join(dir, name);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=' + api,
      '--opt-level=' + level, '--output=' + abc, input]);
    execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
    const record = records.find(item => item.source_status !== 2);
    assert.ok(record?.source_complete, name + JSON.stringify(record?.source_failure));
    const recovered = await import(pathToFileURL(join(output, record.source)));
    for (const key of ['rate', '__proto__', 'cost', Symbol('id'), 5, null]) {
      assert.deepEqual(observeDefinition(recovered, key), observeDefinition(reference, key), name);
    }
  }
}

const dir = mkdtempSync(join(tmpdir(), 'abcd-object-proto-members-'));
try {
  await checkComputedDefinitions(dir);
  const input = join(dir, 'proto.js');
  writeFileSync(input, source);
  for (const level of [0, 1, 2]) {
    const abc = join(dir, `proto-O${level}.abc`);
    const output = join(dir, `out-O${level}`);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
      '--opt-level=' + level, '--output=' + abc, input]);
    execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
    const record = records.find(item => item.source_status !== 2);
    assert.ok(record?.source_complete, `O${level}: ${JSON.stringify(record?.source_failure)}`);
    const bytes = readFileSync(join(output, record.source));
    const {positions} = JSON.parse(readFileSync(join(output, record.method_positions)));
    const protoSpans = positions.map(({begin, end}) => bytes.subarray(begin[0], end[0]).toString())
      .filter(span => span.startsWith('__proto__: '));
    assert.equal(protoSpans.filter(span => span === '__proto__: null').length, 2);
    assert.equal(protoSpans.filter(span => span.endsWith('("proto")')).length, 1);
    const recovered = await import(pathToFileURL(join(output, record.source)));
    const fixed = recovered.fixed();
    assert.equal(Object.getPrototypeOf(fixed), null);
    assert.deepEqual(Reflect.ownKeys(fixed), ['a', 'value']);
    assert.equal(fixed.value, 7);
    const ownProto = recovered.ownProto(11);
    assert.equal(Object.getPrototypeOf(ownProto), null);
    assert.deepEqual(Reflect.ownKeys(ownProto), ['__proto__']);
    assert.equal(Object.getOwnPropertyDescriptor(ownProto, '__proto__').get.name, 'get __proto__');
    assert.equal(ownProto.__proto__, 11);
    for (const proto of [null, 0, undefined, {get inherited() { return this.first * 3; } }]) {
      for (const fail of [undefined, 'first', 'proto', 'last']) {
        const expected = observe(original.ordered, proto, fail);
        const actual = observe(recovered.ordered, proto, fail);
        assert.deepEqual(actual, expected);
        assert.equal(actual.proto, expected.proto);
      }
    }
  }
  console.log('Object prototype setters with members: 120 behavior comparisons passed');
} finally {
  rmSync(dir, {recursive: true, force: true});
}
