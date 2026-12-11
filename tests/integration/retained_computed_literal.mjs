// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, buildDirectory] = process.argv.slice(2);
const root = mkdtempSync(join(buildDirectory, 'retained-computed-literal-'));
const symbol = Symbol('field');
const failure = new Error('original failure');
const cases = [
  ['capture', 'return {[key]: hooks.values[index++]};', 'value'],
  ['prefix', "return {['prefix' + index]: hooks.first(), [key]: hooks.values[index++]};", 'prefix'],
  ['suffix', "return {['prefix' + index]: hooks.values[index++], last: hooks.first()};", 'suffix'],
  ['independent-effects', 'return {[key]: (hooks.tick(), hooks.values[index++])};', 'sequence'],
  ['loop', `let result = {};
    for (let n = 0; n < 3; n++) {
      result = {[key]: hooks.values[index++]};
      hooks.observe(result);
    }
    return result;`, 'loop'],
  ['early-coercion', 'return {[key]: hooks.values[index++], last: hooks.first()};', null],
  ['two-dynamic-keys', 'return {[key]: hooks.values[index++], [hooks.key]: hooks.values[index++]};', null],
  ['buffered-prefix', 'return {first: hooks.first(), [key]: hooks.values[index++]};', null],
  ['exception-handler', 'try { return {[key]: hooks.values[index++]}; } catch(e) { return [index, e]; }', null],
];

function oracle(kind, key, hooks) {
  let index = 0;
  return () => {
    if (kind === 'loop') {
      let result = {};
      for (let n = 0; n < 3; n++) {
        const value = hooks.values[index++];
        result = {[key]: value};
        hooks.observe(result);
      }
      return result;
    }
    if (kind === 'suffix') {
      const first = 'prefix' + index;
      const value = hooks.values[index++];
      return {[first]: value, last: hooks.first()};
    }
    const prefix = kind === 'prefix' ? {['prefix' + index]: hooks.first()} : {};
    if (kind === 'sequence') hooks.tick();
    // Ark DEFINEFIELDBYVALUE converts an evaluated key only after its RHS.
    const value = hooks.values[index++];
    return {...prefix, [key]: value};
  };
}

function observe(make, keyKind, throwsAt) {
  const events = [];
  const copies = [];
  const event = label => {
    events.push(label);
    if (label === throwsAt) throw failure;
  };
  const key = keyKind === 'coercion' ? {[Symbol.toPrimitive]() {
    event('coerce');
    return 'tracked';
  }} : keyKind;
  const values = new Proxy([11, 22, 33, 44, 55, 66], {get(target, name) {
    event('read ' + name);
    return target[name];
  }});
  const hooks = {
    get values() { event('values'); return values; },
    first() { event('first'); return 7; },
    tick() { event('tick'); },
    observe(value) { event('observe'); copies.push(value); },
  };
  const describe = value => {
    assert.equal(Object.getPrototypeOf(value), Object.prototype);
    return Object.getOwnPropertyDescriptors(value);
  };
  const read = make(key, hooks);
  const results = [];
  const identities = new Set();
  for (let run = 0; run < 2; run++) {
    try {
      const result = read();
      results.push(describe(result));
      identities.add(result);
    } catch (error) {
      assert.equal(error, failure);
      results.push('threw');
    }
  }
  return {events, results, observed: copies.map(describe),
    identities: identities.size, observedIdentities: new Set(copies).size};
}

async function checkNestedCatchSnapshots() {
  const cases = [
    ['nested-mutable', '{head: fn(0), inner: {first: fn(1), last: fn(state = 2)}, tail: fn(3)}'],
    ['nested-uniform', '{head: fn(0), inner: {first: fn(1), last: fn(2)}, tail: fn(state = 3)}'],
    ['three-levels', '{head: fn(0), mid: {read: fn(state = 1), inner: {first: fn(2), last: fn(state = 3)}}}'],
  ];
  const observe = (run, throwsAt) => {
    const calls = [];
    const result = run(value => {
      calls.push(value);
      if (calls.length === throwsAt) throw failure;
      return {value};
    });
    return {calls, result};
  };
  let comparisons = 0;
  for (const [name, literal] of cases) {
    const reference = `export function run(fn) {
      let state = 1;
      try { return ${literal}; } catch (error) { return [error, state]; }
    }`;
    const original = await import('data:text/javascript,' + encodeURIComponent(reference));
    for (const opt of [0, 2]) {
      const stem = `${name}-O${opt}`;
      const input = join(root, stem + '.js'), abc = join(root, stem + '.abc'), output = join(root, stem);
      writeFileSync(input, reference);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${stem} ${JSON.stringify(record?.source_failure)}`);
      const source = readFileSync(join(output, record.source), 'utf8');
      const restored = await import('data:text/javascript,' + encodeURIComponent(source) + '#' + stem);
      for (const throwsAt of [0, 1, 2, 3, 4]) {
        assert.deepEqual(observe(restored.run, throwsAt), observe(original.run, throwsAt), stem);
        ++comparisons;
      }
    }
  }
  return comparisons;
}

let comparisons = 0;
try {
  for (const [name, body, kind] of cases) {
    for (const opt of [0, 2]) {
      const stem = `${name}-O${opt}`;
      const input = join(root, stem + '.js');
      const abc = join(root, stem + '.abc');
      const output = join(root, stem);
      writeFileSync(input, `export function make(key, hooks) {
        let index = 0;
        return () => { ${body} };
      }`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.planned_source?.endsWith(`/${stem}.mjs`) ||
        row.planned_source?.endsWith(`/${stem}.ets`));
      assert.ok(record, stem);
      if (!kind) {
        assert.equal(record.source_status, 3, stem);
        assert.ok(record.source_failure.causes.some(cause =>
          cause.domain === 'abcd::source::EvaluationInputCheck' && cause.value === 8), stem);
        continue;
      }
      assert.equal(record.source_complete, true, stem + JSON.stringify(record.source_failure));
      const source = readFileSync(join(output, record.source), 'utf8');
      const {make} = await import('data:text/javascript,' + encodeURIComponent(source));
      let inheritedWrites = 0;
      const inherited = Object.getOwnPropertyDescriptor(Object.prototype, 'tracked');
      Object.defineProperty(Object.prototype, 'tracked', {
        configurable: true, set() { inheritedWrites++; },
      });
      try {
        for (const key of ['tracked', '__proto__', 'coercion', 'prefix0', symbol, 5]) {
          for (const throwsAt of [null, 'first', 'tick', 'values', 'read 0', 'read 1', 'coerce', 'observe']) {
            const expected = observe((...args) => oracle(kind, ...args), key, throwsAt);
            assert.deepEqual(observe(make, key, throwsAt), expected, `${stem} ${String(key)} ${throwsAt}`);
            comparisons++;
          }
        }
      } finally {
        if (inherited) Object.defineProperty(Object.prototype, 'tracked', inherited);
        else delete Object.prototype.tracked;
      }
      assert.equal(inheritedWrites, 0, stem);
    }
  }
  const initialized = [
    ['initialized-object', '{__proto__: null, first: entry, second: entry}', 'keyName()'],
    ['initialized-arrays', '[[entry, entry], [entry]]', 'Symbol.iterator'],
    ['initialized-mixed', '{first: [entry], second: entry}', 'keyName()'],
  ];
  for (const [name, literal, key] of initialized) {
    const reference = `let entry = 3;
      export function setEntry(value) { entry = value; }
      export function keyName() { return 'method'; }
      export const ready = ${literal};
      export const named = {[${key}]: function () { return entry; }};
    `;
    const expected = await import('data:text/javascript,' + encodeURIComponent(reference));
    for (const opt of [0, 2]) {
      expected.setEntry(3);
      const stem = `${name}-O${opt}`;
      const input = join(root, stem + '.js'), abc = join(root, stem + '.abc'), output = join(root, stem);
      writeFileSync(input, reference);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${stem} ${JSON.stringify(record?.source_evaluation)}`);
      const restored = readFileSync(join(output, record.source), 'utf8');
      const actual = await import('data:text/javascript,' + encodeURIComponent(restored) + '#' + stem);
      const keys = Reflect.ownKeys(expected.named);
      assert.deepEqual(Reflect.ownKeys(actual.named), keys);
      assert.equal(actual.named[keys[0]].name, expected.named[keys[0]].name);
      for (const value of [3, undefined, null, 7]) {
        actual.setEntry(value);
        expected.setEntry(value);
        assert.deepEqual(actual.ready, expected.ready);
        assert.equal(actual.named[keys[0]](), expected.named[keys[0]]());
        ++comparisons;
      }
    }
  }
  comparisons += await checkNestedCatchSnapshots();
  console.log(JSON.stringify({comparisons}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
