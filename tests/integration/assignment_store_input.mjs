// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-assignment-store-input-'));
const variants = [
  ['named', 'let value = target.field = make(); return [read];'],
  ['computed', 'let value = target[key()] = make(); return [read];'],
  ['cell', 'let inner; const readInner = () => inner; let value = inner = make(); return [read, readInner];'],
  ['selected', 'let value = target.field = flag ? make() : other(); return [read];'],
  ['short-circuit', 'let value = target.field = flag || make(); return [read];'],
  ['split-store', 'const saved = make(); target.field = saved; let value = saved; return [read];'],
  ['independent-read', 'const saved = make(); target.field = saved; let value = target.field; return [read];'],
  ['escaped', 'publish(read); let value = target.field = make(); return [read];'],
];

function observe(probe, flag, empty, fault) {
  const events = [], failure = {};
  const first = {kind: 'first'}, second = {kind: 'second'}, replacement = {kind: 'replacement'};
  let escaped;
  const step = (event, value) => {
    events.push(event);
    if (events.length === fault) throw failure;
    return value;
  };
  const inspect = value =>
    value === first ? 'first' : value === second ? 'second' : value === replacement ? 'replacement' : value;
  const read = callback => {
    try { return inspect(callback()); }
    catch (error) { assert.ok(error instanceof ReferenceError); return 'TDZ'; }
  };
  const target = {
    get field() { return step('getter', replacement); },
    set field(value) {
      assert.equal(this, target);
      step(['setter', inspect(value)]);
      if (escaped) step(['during setter', read(escaped)]);
      return replacement;
    },
  };
  const make = () => step('make', empty ? undefined : first);
  const other = () => step('other', second);
  const key = () => step('key', {[Symbol.toPrimitive]() { return step('convert key', 'field'); }});
  const publish = callback => { escaped = callback; step(['early', read(callback)]); };
  try {
    const result = probe(target, make, other, key, flag, publish).map(read);
    return {events, result};
  } catch (error) {
    assert.equal(error, failure);
    return {events, threw: true, late: escaped && read(escaped)};
  }
}

function observeInvocationStore(probe, reset, fault) {
  const trace = [], marker = {};
  let read, clear;
  const step = (name, value) => {
    trace.push([name, read?.()]);
    if (fault === name) throw marker;
    return value;
  };
  const target = {
    get m() { return step('getter', function (value) {
      assert.equal(this, target);
      assert.equal(value, target);
      step('invoke');
    }); },
  };
  const receiver = () => step('receiver', target);
  const factory = (done, release) => {
    clear = release;
    done();
    return step('factory', target);
  };
  const key = () => step('key', 'm');
  const accept = probe(receiver, factory, callback => { read = callback; }, key);
  try {
    accept(1);
    accept(2);
    if (reset) {
      trace.push(['clear', clear()]);
      accept(3);
    }
  } catch (error) {
    assert.equal(error, marker);
  }
  return {trace, last: read()};
}

async function compareInvocationStores() {
  const dependency = 'export function make(first, a, b) { return first(a, b); } export function input(x) { return x; }';
  writeFileSync(join(directory, 'store-dependency.mjs'), dependency);
  const cases = [
    ['import', 'input(obj(next))', 'current = make(first, a, b)'],
    ['direct', 'obj(next)', 'current = make(first, a, b)'],
    ['computed', 'obj(next)', 'current = make(first, a, b)', '[key()]'],
  ];
  let comparisons = 0;
  for (const [name, receiver, argument, member = '.m'] of cases) {
    const source = `import { make, input } from './store-dependency.mjs';
      export function probe(obj, first, publish, key) {
        let current = null, pending = false, value = null;
        const a = () => { pending = false; };
        const b = () => { current = null; return value; };
        publish(() => value);
        return next => {
          pending = true;
          value = next;
          if (!current) ${receiver}${member}(${argument});
        };
      }`;
    const input = join(directory, `invocation-store-${name}.mjs`);
    writeFileSync(input, source);
    const {probe: original} = await import(pathToFileURL(input));
    for (const api of [12, 24]) for (const opt of [0, 1, 2]) {
      const output = join(directory, `invocation-store-${name}-API${api}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/API${api}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      writeFileSync(join(output, 'sources', 'store-dependency.mjs'), dependency);
      const {probe: actual} = await import(pathToFileURL(join(output, record.source)));
      for (const reset of [false, true]) for (const fault of ['', 'receiver', 'key', 'getter', 'factory', 'invoke']) {
        assert.deepEqual(observeInvocationStore(actual, reset, fault), observeInvocationStore(original, reset, fault),
          `${name}/API${api}/O${opt}/${reset}/${fault}`);
        ++comparisons;
      }
    }
  }
  return comparisons;
}

async function compareSelectedCallAssignments() {
  const rhs = 'state.viewModel?.editing() ?? null';
  const cases = [
    ['named', `return api.copy(state.original = ${rhs});`],
    ['computed', `return api.copy(state[state.key] = ${rhs});`],
    ['captured', `return () => api.copy(state.original = ${rhs});`],
    ['independent', `state.original = ${rhs}; return api.copy(state.original);`],
  ];
  function observe(run, captured, mode, fault) {
    const trace = [], failure = {};
    const step = (event, result) => {
      trace.push(event);
      if (trace.length === fault) throw failure;
      return result;
    };
    const api = {get copy() {
      return step('callee', function (value) {
        assert.equal(this, api);
        return step(['invoke', value], value);
      });
    }};
    const model = {get editing() {
      return step('method', function () {
        assert.equal(this, model);
        return step('rhs', mode);
      });
    }};
    const state = {
      get key() { return step('key', {[Symbol.toPrimitive]() { return step('key coercion', 'original'); }}); },
      get viewModel() { return step('model', mode === 'no model' ? null : model); },
      get original() { return step('read after write', 'property value'); },
      set original(value) {
        assert.equal(this, state);
        step(['setter', value]);
        Object.defineProperty(api, 'copy', {value(argument) {
          assert.equal(this, api);
          return step(['replacement', argument], argument);
        }});
      },
    };
    try {
      const result = run(api, state);
      return {trace, result: captured ? result() : result};
    } catch (error) {
      assert.equal(error, failure);
      return {trace, threw: true};
    }
  }
  let comparisons = 0;
  for (const [name, body] of cases) {
    const source = `export function run(api, state) { ${body} }`;
    const input = join(directory, `selected-call-assignment-${name}.js`);
    writeFileSync(input, source);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(source));
    for (const opt of [0, 1, 2]) {
      const label = `selected-call-assignment-${name}-O${opt}`;
      const output = join(directory, label), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const {run: actual} = await import(pathToFileURL(join(output, record.source)));
      const captured = name === 'captured';
      for (const mode of ['no model', undefined, null, false, 0, '', 'present']) {
        const {trace, result} = observe(original, captured, mode, 0);
        if (name === 'independent') {
          assert.deepEqual(trace.at(-1), ['replacement', 'property value']);
        } else {
          assert.equal(trace[0], 'callee');
          assert.deepEqual(trace.at(-1), ['invoke', mode === 'no model' ? null : mode ?? null]);
        }
        assert.equal(result, trace.at(-1)[1]);
        for (let fault = 0; fault <= trace.length; ++fault) {
          assert.deepEqual(observe(actual, captured, mode, fault), observe(original, captured, mode, fault),
            `${label}/${String(mode)}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

try {
  let count = 0;
  for (const [name, body] of variants) {
    const source = `export function probe(target, make, other, key, flag, publish) {
      const read = () => value;
      ${body}
    }`;
    const {probe: original} = await import('data:text/javascript,' + encodeURIComponent(source));
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const output = join(directory, `${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${name}/O${opt} ${JSON.stringify(row?.source_failure)}`);
      const {probe: actual} = await import(pathToFileURL(join(output, row.source)));
      for (const flag of [false, true]) for (const empty of [false, true]) {
        const successful = observe(original, flag, empty, 0);
        for (let fault = 0; fault <= successful.events.length; ++fault) {
          assert.deepEqual(observe(actual, flag, empty, fault), observe(original, flag, empty, fault),
            `${name}/O${opt}/${flag}/${empty}/${fault}`);
          ++count;
        }
      }
    }
  }
  console.log(`Assignment-result lexical stores: ${count} behavior comparisons passed`);
  console.log(`Retained invocation stores: ${await compareInvocationStores()} behavior comparisons passed`);
  console.log(`Selected call assignments: ${await compareSelectedCallAssignments()} behavior comparisons passed`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
