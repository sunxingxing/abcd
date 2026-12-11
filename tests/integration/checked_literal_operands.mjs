// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const variants = {
  named: '{id: host.id, params: []}.id',
  computed: '{id: host.id, params: []}[host.key()]',
  binary: '{id: host.id, params: []}.id + host.extra',
  nestedArray: '[{id: host.id, params: []}, []][0].id',
  scalar: 'host.id',
};

let moduleLoad = 0;
async function observe(text, earlyFailure, lateFailure) {
  const events = [];
  const sentinel = {};
  const context = {};
  let failure = earlyFailure;
  const log = name => {
    events.push(name);
    if (name === failure) throw sentinel;
  };
  const resource = {
    get finish() {
      log('finish getter');
      return function(value) {
        assert.equal(this, resource);
        log('finish call');
        return value * 2;
      };
    },
  };
  const response = {get resource() { log('resource getter'); return resource; }};
  const host = {
    get factory() {
      log('factory getter');
      return function(input, value) {
        assert.equal(this, host);
        assert.equal(input, context);
        assert.equal(value, 42);
        log('factory call');
        return {get then() {
          log('then getter');
          return (resolve, reject) => {
            log('then call');
            if (failure === 'reject') reject(sentinel);
            else resolve(response);
          };
        }};
      };
    },
    get id() { log('id getter'); return 5; },
    key() { assert.equal(this, host); log('key call'); return 'id'; },
    get extra() { log('extra getter'); return {[Symbol.toPrimitive]() { log('coerce'); return 7; }}; },
    caught(error) {
      assert.equal(this, host);
      assert.ok(error === sentinel || error instanceof ReferenceError);
      log(error === sentinel ? 'caught sentinel' : 'caught TDZ');
      return error === sentinel ? 'sentinel' : 'TDZ';
    },
  };
  globalThis.abcHarness = {host, context};
  try {
    const module = await import('data:text/javascript;base64,' + Buffer.from(text).toString('base64') + '#' + moduleLoad++);
    const early = await module.early;
    assert.deepEqual(events, ['factory getter', earlyFailure ? 'caught sentinel' : 'caught TDZ']);
    failure = lateFailure;
    return {early, late: await module.run(host, context), events};
  } finally {
    delete globalThis.abcHarness;
  }
}

const stagedFields = 'first: input.first, value: cell.read(input), ';
const computedField = 'selected: (input.choice ?? input.fallback).key';
const stagedVariants = {
  stagedConditional: stagedFields + computedField,
  stagedTrailing: stagedFields + computedField + ', last: input.last',
  stagedSelection: stagedFields + 'selected: input.choice ?? input.fallback',
  stagedReference: stagedFields + 'selected: (input.choice ?? input.fallback).get()',
  stagedOuter: stagedFields + computedField,
  stagedSnapshot: stagedFields.replace('input.first', '(state = 1, input.first)') + computedField,
};
const stagedSource = (fields, snapshot, outer) => {
  const call = `sink.deliver(cell.wrap({${fields}}))`;
  return `export function make(expose, original) {
  const run = (sink, input) => {
    ${snapshot ? 'let state = 0;' : ''}
    try { return ${outer ? `sink.finish(${call})` : call}; }
    catch (error) { return ${snapshot ? '[state, error]' : 'error'}; }
  };
  expose(run);
  let cell = original;
  return run;
}`;
};
const stagedLoad = async text =>
  (await import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'))).make;
function observeStaged(make, initialized, choose, fault, replace) {
  const trace = [];
  const sentinel = {};
  const at = (event, value) => {
    trace.push(event);
    if (event === fault) throw sentinel;
    return value;
  };
  const alternate = () => at('unexpected lookup', -1);
  const sink = {
    get deliver() { return at('outer getter', function(value) {
      assert.equal(this, sink);
      return at('outer call', value);
    }); },
    get finish() { return at('finish getter', function(value) {
      assert.equal(this, sink);
      return at('finish call', value);
    }); },
  };
  const cell = {
    get wrap() { return at('wrap getter', function(value) { assert.equal(this, cell); return at('wrap call', value); }); },
    get read() { return at('field getter', function(value) {
      assert.equal(this, cell);
      assert.equal(value, input);
      return at('field call', 5);
    }); },
  };
  // Keep the identity of each selection through lookup and invocation.
  const makeItem = label => {
    const value = {get key() { return at(label + ' key', 7); }};
    Object.defineProperty(value, 'get', {get() { return at(label + ' getter', function() {
      assert.equal(this, value);
      return at(label + ' call', 11);
    }); }});
    return value;
  };
  const input = {
    get first() {
      if (replace) {
        Object.defineProperty(sink, 'deliver', {get: alternate, configurable: true});
        Object.defineProperty(cell, 'wrap', {get: alternate, configurable: true});
      }
      return at('first', 3);
    },
    get choice() { return at('choice', choose ? makeItem('choice') : null); },
    get fallback() { return at('fallback', makeItem('fallback')); },
    get last() { return at('last', 13); },
  };
  let result;
  const run = make(fn => { if (!initialized) result = fn(sink, input); }, cell);
  if (initialized) result = run(sink, input);
  const describe = value => {
    if (value === sentinel) return 'original exception';
    if (value instanceof ReferenceError) return 'TDZ';
    if (Array.isArray(value)) return value.map(describe);
    // A flat field can retain the selected object itself. Reading its getter
    // to compare results would add an event that the original never executed.
    if (value && typeof value === 'object') return Object.entries(Object.getOwnPropertyDescriptors(value))
      .map(([key, descriptor]) => [key, Object.hasOwn(descriptor, 'value') ? describe(descriptor.value) : 'getter']);
    return value;
  };
  return {trace, result: describe(result)};
}

async function compareStaged(root) {
  let count = 0;
  const faults = [undefined, 'outer getter', 'wrap getter', 'first', 'field getter', 'field call',
    'choice', 'choice key', 'choice getter', 'choice call', 'fallback', 'fallback key', 'fallback getter',
    'fallback call', 'last', 'wrap call', 'outer call', 'finish getter', 'finish call'];
  for (const [name, fields] of Object.entries(stagedVariants)) {
    const snapshot = name === 'stagedSnapshot';
    const source = stagedSource(fields, snapshot, name === 'stagedOuter');
    const original = await stagedLoad(source);
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    for (const api of snapshot ? [24] : [13, 24]) for (const level of [0, 2]) {
      const label = `${name}-${api}-O${level}`;
      const output = join(root, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--record-name=${name}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(row => row.source_status !== 2);
      if (snapshot) {
        assert.equal(record.source_status, 3, label);
        assert.ok(record.source_failure.call_reference.checked, label);
        assert.deepEqual(observeStaged(original, true, true, 'wrap getter', false).result, [0, 'original exception']);
        assert.deepEqual(observeStaged(original, true, true, 'first', false).result, [1, 'original exception']);
        continue;
      }
      assert.equal(record.source_status, 0, `${label}: ${JSON.stringify(record.source_failure)}`);
      const recovered = await stagedLoad(readFileSync(join(output, record.source), 'utf8'));
      for (const initialized of [false, true]) for (const choose of [false, true])
      for (const fault of faults) for (const replace of [false, true]) {
        assert.deepEqual(observeStaged(recovered, initialized, choose, fault, replace),
          observeStaged(original, initialized, choose, fault, replace), `${label}: ${fault}`);
        ++count;
      }
    }
  }
  return count;
}

const root = mkdtempSync(join(tmpdir(), 'abcd-checked-literal-operands-'));
let cases = 0;
try {
  for (const [name, argument] of Object.entries(variants)) {
    const source = `export async function run(host, context) {
      try { return (await host.factory(context, value)).resource.finish(${argument}); }
      catch (error) { return host.caught(error); }
    }
    export const early = run(globalThis.abcHarness.host, globalThis.abcHarness.context);
    let value = 42;`;
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    for (const api of [13, 18, 24]) for (const level of [0, 2]) {
      const output = join(root, `${name}-${api}-${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--record-name=${name}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(row => row.source_status !== 2);
      assert.equal(record.source_status, 0, `${name}/${api}/O${level}: ${JSON.stringify(record.source_failure)}`);
      const recovered = readFileSync(join(output, record.source), 'utf8');
      for (const earlyFailure of [undefined, 'factory getter']) {
        for (const lateFailure of [undefined, 'factory getter', 'factory call', 'then getter', 'then call', 'reject',
          'resource getter', 'finish getter', 'id getter', 'key call', 'extra getter', 'coerce', 'finish call']) {
          assert.deepEqual(await observe(recovered, earlyFailure, lateFailure), await observe(source, earlyFailure, lateFailure),
            `${name}/${api}/O${level}: ${earlyFailure}, ${lateFailure}`);
          cases++;
        }
      }
    }
  }
  const staged = await compareStaged(root);
  console.log(`${cases} native literal comparisons and ${staged} staged argument comparisons`);
} finally {
  rmSync(root, {recursive: true, force: true});
}
