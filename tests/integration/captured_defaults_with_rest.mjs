// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const moduleUrl = text => 'data:text/javascript;base64,' + Buffer.from(text).toString('base64');
const load = text => import(moduleUrl(text));
const directory = mkdtempSync(join(process.cwd(), 'abcd-captured-default-rest-'));
const cases = [
  ['async', 'export async function run(a = "", b, c, ...tail) { return new Promise(resolve => resolve([a, b, c, tail])); }', 0],
  ['method', `export class Owner {
    static async run(a = "", b, c, ...tail) { return new Promise(resolve => resolve([a, b, c, tail])); }
  }`, 0],
  ['parameter', 'export async function run(a, b, c = a, ...tail) { return new Promise(resolve => resolve([a, b, c, tail])); }', 2],
  ['sync', 'export function run(a = "", b, c, ...tail) { return () => [a, b, c, tail]; }', 0],
  ['required', 'export async function run(a, b, c, ...tail) { return new Promise(resolve => resolve([a, b, c, tail])); }', 3],
];
const userCodeDefault = `export async function run(a, b = a.make(), ...tail) {
  return new Promise(resolve => resolve([a, b, tail]));
}`;
const callbackCases = [
  ['named-default', `export function factory(options) {
    return async function run(a = '', b = options.make, c = options.count, ...tail) {
      return new Promise(resolve => resolve([b, c, tail]));
    };
  }`, 0],
  ['computed-default', `export async function run(a, key, b = a[key], ...tail) {
    return new Promise(resolve => resolve([b, key, tail]));
  }`, 2],
  ['call-default', userCodeDefault, 1],
];
const exposedTail = `export async function run(inspect, value = inspect(() => tail), ...tail) {
  return new Promise(resolve => resolve([value, tail]));
}`;
const guardedFactory = (isAsync, fallback = 'later') => `export function factory(early) {
  const run = ${isAsync ? 'async ' : ''}function run(a, b, c, d = ${fallback}, ...tail) {
    ${isAsync ? 'return new Promise(resolve => resolve([a, b, c, d, tail]));'
    : 'return () => [a, b, c, d, tail];'}
  };
  if (early) return run;
  let later = 'ready';
  return run;
}`;
const guardedModule = `export async function run(a, b, c, d = later, ...tail) {
  return new Promise(resolve => resolve([a, b, c, d, tail]));
}
let later = 'ready';`;
const provider = moduleUrl('export let value; export function set(next) { value = next; }');
const moduleDefaultCases = [
  ['import-default', 'import {value} from "./provider.mjs";', 'value', 'return [a, b, tail];'],
  ['import-closure', 'import {value as fallback} from "./provider.mjs";', 'fallback',
    'return new Promise(resolve => resolve([a, b, tail]));'],
  ['import-member', 'import {value} from "./provider.mjs";', 'value.tag', 'return [a, b, tail];'],
  ['module-local', 'let value = "local"; export {value};', 'value', 'return [a, b, tail];'],
];
const loadModuleDefault = source => load(source.replaceAll('./provider.mjs', provider));

function exportRecord(label, source, opt) {
  const input = join(directory, label + '.js');
  const output = join(directory, `${label}-O${opt}`);
  writeFileSync(input, source);
  execFileSync(compiler, ['--module', '--merge-abc', `--opt-level=${opt}`, `--output=${output}.abc`, input]);
  execFileSync(engine, [`${output}.abc`, output, '--debug-artifacts', '--workers', '8']);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const record = records.find(row => row.source_status !== 2);
  assert.ok(record);
  return {output, record};
}

async function observe(module, label, length, args) {
  const run = label === 'method' ? module.Owner.run : module.run;
  assert.equal(run.length, length);
  const read = async () => {
    const value = await run.apply(module.Owner, args);
    if (label !== 'sync') return value;
    const captured = value();
    assert.equal(value()[3], captured[3]);
    return captured;
  };
  const [a, b, c, rest] = await read();
  const [, , , other] = await read();
  assert.notEqual(rest, other);
  assert.deepEqual(rest, args.slice(3));
  for (const [index, item] of rest.entries()) assert.equal(item, args[index + 3]);
  rest.push('change');
  assert.deepEqual(other, args.slice(3));
  return {a, b, c, rest: other};
}

async function observeGuarded(module, early, args) {
  const run = module.factory ? module.factory(early) : module.run;
  assert.equal(run.length, 3);
  const events = [];
  let settled;
  try {
    const value = run(...args);
    if (typeof value === 'function') {
      events.push(['return', value()]);
    } else {
      settled = value.then(value => events.push(['resolve', value]),
        error => events.push(['reject', error.name]));
      events.push(['promise']);
    }
  } catch (error) {
    events.push(['throw', error.name]);
  }
  queueMicrotask(() => events.push(['tick']));
  await settled;
  return events;
}

async function observeCallback(module, label, length, mode) {
  const effects = [];
  const marker = {touched: 0};
  const failure = new Error('before rest');
  const read = receiver => {
    effects.push(['read', receiver === options]);
    marker.touched++;
    if (mode === 'throw') throw failure;
    return marker;
  };
  const base = {
    get make() {
      if (label === 'call-default') {
        effects.push(['resolve method', this === options]);
        return function() { return read(this); };
      }
      return read(this);
    },
    get count() { effects.push(['count']); return marker.touched; },
  };
  const options = label === 'computed-default' ? new Proxy(base, {
    get(target, name, receiver) {
      effects.push(['proxy', name]);
      return Reflect.get(target, name, receiver);
    },
  }) : base;
  const run = module.factory ? module.factory(options) : module.run;
  assert.equal(run.length, length);
  const provided = mode === 'provided' ? null : undefined;
  const key = {[Symbol.toPrimitive]() {
    effects.push(['key']);
    return 'make';
  }};
  const args = label === 'named-default' ? [undefined, provided, undefined] :
    label === 'computed-default' ? [options, key, provided] : [options, provided];
  const tail = mode === 'empty' ? [] : [marker, 7];
  const pending = run(...args, ...tail);
  if (mode === 'throw') {
    await assert.rejects(pending, error => error === failure);
    assert.ok(!effects.some(([kind]) => kind === 'count'));
    return effects;
  }
  const result = await pending;
  assert.equal(result[label === 'call-default' ? 1 : 0], mode === 'provided' ? null : marker);
  if (label === 'computed-default') assert.equal(result[1], key);
  assert.deepEqual(result[2], tail);
  if (tail.length) assert.equal(result[2][0], marker);
  if (mode === 'provided') assert.equal(marker.touched, 0);
  return effects;
}

async function observeModuleDefault(module, bindings, label, marker) {
  const {run} = module;
  const member = label === 'import-member';
  const local = label === 'module-local';
  assert.equal(run.length, 1);
  const events = [];
  for (const value of [marker, 0]) {
    bindings.set(member ? {get tag() { events.push('get'); return value; }} : value);
    const [, omitted, empty] = await run('first');
    const [, explicit, rest] = await run('first', undefined, marker, 4);
    assert.equal(omitted, local ? 'local' : value);
    assert.equal(explicit, omitted);
    assert.deepEqual(empty, []);
    assert.deepEqual(rest, [marker, 4]);
    assert.equal(rest[0], marker);
    const [, provided, other] = await run('first', null, marker, 4);
    assert.equal(provided, null);
    assert.notEqual(rest, other);
    rest.pop();
    assert.deepEqual(other, [marker, 4]);
  }
  if (member) {
    assert.equal(events.length, 4);
    const failure = new Error('module default');
    bindings.set({get tag() { events.push('throwing get'); throw failure; }});
    const rejected = run(0).then(() => assert.fail('default should reject'), error => {
      assert.equal(error, failure);
      events.push('reject');
    });
    events.push('promise');
    queueMicrotask(() => events.push('tick'));
    await rejected;
  }
  return events;
}

let comparisons = 0;
let guardedComparisons = 0;
let callbackComparisons = 0;
let moduleComparisons = 0;
try {
  const marker = {};
  for (const [label, source, length] of cases) {
    const original = await load(source);
    for (const opt of [0, 1, 2]) {
      const {output, record} = exportRecord(label, source, opt);
      assert.ok(record.source_complete, `${label} O${opt} ${JSON.stringify(record.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      const cases = [[], [undefined, marker], [null, 1, undefined], [marker, 0, null, undefined, marker],
        [false, marker, 2, 3, 'extra']];
      for (const args of cases) {
        assert.deepEqual(await observe(recovered, label, length, args), await observe(original, label, length, args));
        ++comparisons;
      }
    }
  }
  for (const opt of [0, 1, 2]) {
    for (const [label, source, async, canSkipInitialization] of [
      ['guarded-async', guardedFactory(true), true, true],
      ['guarded-sync', guardedFactory(false), false, true],
      ['guarded-module', guardedModule, true, false],
    ]) {
      const original = await load(source);
      const {output, record} = exportRecord(label, source, opt);
      assert.ok(record.source_complete, `${label} O${opt} ${JSON.stringify(record.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const early of canSkipInitialization ? [false, true] : [false]) {
        for (const args of [[], [1, 2, 3, undefined, marker], [1, 2, 3, null, marker, 5]]) {
          const expected = await observeGuarded(original, early, args);
          const actual = await observeGuarded(recovered, early, args);
          assert.deepEqual(actual, expected);
          const completion = actual.find(([kind]) => kind !== 'promise' && kind !== 'tick');
          if (early && args[3] === undefined) {
            assert.deepEqual(completion, [async ? 'reject' : 'throw', 'ReferenceError']);
          } else {
            assert.equal(completion[0], async ? 'resolve' : 'return');
            assert.equal(completion[1][3], args[3] === undefined ? 'ready' : args[3]);
            assert.deepEqual(completion[1][4], args.slice(4));
          }
          ++guardedComparisons;
        }
      }
    }
    for (const [label, source] of [
      ['capture-first', `export function factory(x, cb) {
        const base = x;
        return function run(a = base, ...tail) { return cb(a, () => tail); };
      }`],
      ['capture-later', `export function factory(x, cb) {
        const make = function run(a = base, ...tail) { return cb(a, () => tail); };
        let base = x;
        return make;
      }`],
    ]) {
      const {output, record} = exportRecord(label, source, opt);
      assert.ok(record.source_complete, label + JSON.stringify(record.source_failure));
      for (const module of [await load(source), await load(readFileSync(join(output, record.source), 'utf8'))]) {
        const run = module.factory(marker, (a, read) => [a, read]);
        assert.equal(run.length, 0);
        const [value, read] = run(undefined, 1, marker);
        assert.equal(value, marker);
        assert.equal(run(null)[0], null);
        assert.equal(run(false)[0], false);
        assert.deepEqual(read(), [1, marker]);
        assert.equal(read(), read());
        assert.notEqual(read(), run(undefined, 1, marker)[1]());
        assert.throws(module.factory(marker, () => { throw marker; }), error => error === marker);
      }
    }
    for (const [label, source, length] of callbackCases) {
      const original = await load(source);
      const {output, record} = exportRecord(label, source, opt);
      assert.ok(record.source_complete, `${label} O${opt} ${JSON.stringify(record.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const mode of ['default', 'empty', 'provided', 'throw']) {
        assert.deepEqual(await observeCallback(recovered, label, length, mode),
          await observeCallback(original, label, length, mode));
        ++callbackComparisons;
      }
    }
    for (const [label, prefix, initializer, body] of moduleDefaultCases) {
      const source = `${prefix}
export async function run(a, b = ${initializer}, ...tail) { ${body} }`;
      const {output, record} = exportRecord(label, source, opt);
      assert.ok(record.source_complete, `${label} O${opt} ${JSON.stringify(record.source_failure)}`);
      const original = await loadModuleDefault(source);
      const recovered = await loadModuleDefault(readFileSync(join(output, record.source), 'utf8'));
      const bindings = await import(provider);
      assert.deepEqual(await observeModuleDefault(recovered, bindings, label, marker),
        await observeModuleDefault(original, bindings, label, marker));
      ++moduleComparisons;
    }
    const original = await load(exposedTail);
    const result = await original.run(readTail => {
      assert.throws(readTail, ReferenceError);
      return 'still uninitialized';
    }, undefined, marker);
    assert.deepEqual(result, ['still uninitialized', [marker]]);
    const {record} = exportRecord('exposed-tail', exposedTail, opt);
    assert.equal(record.source_status, 3, JSON.stringify(record));
    assert.ok(record.source_failure.causes.some(cause =>
      cause.domain === 'abcd::source::RestOwnershipError' && cause.value === 3));
  }
  console.log(`${comparisons} captured-default/rest, ${guardedComparisons} TDZ, ` +
    `${callbackComparisons} callback and ${moduleComparisons} module comparisons, ` +
    'two early-closure refusals');
} finally {
  rmSync(directory, {recursive: true, force: true});
}
