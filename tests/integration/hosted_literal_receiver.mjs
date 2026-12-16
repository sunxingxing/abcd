// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import {sourceBody} from './source_header.mjs';
import assert from 'node:assert/strict';
import {execFileSync, spawnSync} from 'node:child_process';
import {existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [probe, engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(process.cwd(), 'abcd-hosted-literal-'));
const host = ['--host-iterator-bindings', 'fixtureAcquire', 'fixtureCheck', 'fixtureCall'];
const cases = {
  caught: 'try { return [...make().collect(source || {}), ...tail]; } catch (e) { return report(e); }',
  twoCall: 'return [...make().collect(source || {}), ...make().collect(tail || {})];',
};
const load = async text => (await import(`data:text/javascript,${encodeURIComponent(text)}`)).run;

function exportSource(abc, output, options = []) {
  execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts', ...options]);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const [record] = manifest.records.filter(row => row.source_status !== 2);
  assert.equal(record?.source_complete, true);
  assert.equal(record.host_operations, undefined, 'native calls and spread need no host operations');
  return readFileSync(join(output, record.source), 'utf8');
}

function checkInvalidBindings(abc) {
  const output = join(directory, 'invalid');
  for (const options of [
    host.slice(0, -1),
    ['--host-iterator-bindings', 'same', 'same', 'fixtureCall'],
    ['--host-iterator-bindings', 'eval', 'fixtureCheck', 'fixtureCall'],
    ['--host-iterator-bindings', 'fixtureAcquire', 'class', 'fixtureCall'],
    ['--host-iterator-bindings', 'fixtureAcquire', 'fixtureCheck', 'bad.name'],
    [...host, ...host],
  ]) {
    const result = spawnSync(engine, [abc, output, ...options], {encoding: 'utf8'});
    assert.equal(result.status, 1, options.join(' '));
    assert.match(result.stderr, /usage: abcd/);
    assert.equal(existsSync(output), false);
  }
}

function observe(run, source, fail) {
  const trace = [];
  const fault = {};
  const mark = event => {
    trace.push(event);
    if (trace.length === fail) throw fault;
  };
  let count = 0;
  const make = () => {
    const number = ++count;
    mark(`make ${number}`);
    const receiver = {get collect() {
      mark(`lookup ${number}`);
      return function(value) {
        assert.equal(this, receiver);
        mark(`collect ${number}`);
        return [value === 7 ? 7 : number];
      };
    }};
    return receiver;
  };
  const tail = {[Symbol.iterator]() {
    mark('iterator');
    let done = false;
    return {next() {
      mark('next');
      const step = {done, get value() { mark('value'); return 3; }};
      done = true;
      return step;
    }};
  }};
  try {
    const result = run(make, source, tail, error => {
      assert.equal(error, fault);
      trace.push('catch');
      return fault;
    });
    return {trace, result: result === fault ? 'caught' : result};
  } catch (error) {
    assert.equal(error, fault);
    return {trace, result: 'thrown'};
  }
}

// The Boolean result is discarded, but a conditional getter can replace
// the saved method or throw. Neither outcome permits a second lookup.
async function checkDiscardedPredicate(level, operator, entry, prefix) {
  const label = entry + '-predicate-' + level + (operator === '||' ? '-or' : '-and');
  const code = prefix + `export function run(receiver, input) {
    return receiver.send((!!(input.first ${operator} input.next), 1));
  }`;
  const file = join(directory, label + '.js');
  const abc = file + '.abc';
  const output = join(directory, label);
  writeFileSync(file, code);
  execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
    '--opt-level=' + level, '--output=' + abc, file]);
  execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
  const row = records.find(item => item.source_status !== 2);
  assert.equal(row.source_status, 5, JSON.stringify(row.source_failure));
  const recovered = await load(readFileSync(join(output, row.approximate_source), 'utf8'));
  const original = await load(code);
  // An explicit host must keep its own binding, including in phased entries.
  const hosted = output + '-hosted';
  execFileSync(engine, [abc, hosted, '--workers', '8', '--debug-artifacts', ...host]);
  const exact = JSON.parse(readFileSync(join(hosted, 'manifest.json'))).records
    .find(item => item.source_status !== 2);
  assert.equal(exact.source_complete, true, JSON.stringify(exact.source_failure));
  assert.equal(exact.host_operations.call_receiver, 'fixtureCall');
  assert.doesNotMatch(readFileSync(join(hosted, exact.source), 'utf8'), /Reflect\.apply/);
  function observeCall(run, first, fault) {
    const events = [];
    const issue = {};
    const touch = name => {
      events.push(name);
      if (name === fault) throw issue;
    };
    const receiver = {get send() {
      touch('lookup');
      return function (value) { touch('call'); return [this === receiver, value]; };
    }};
    const input = {
      get first() { touch('first'); return first; },
      get next() {
        touch('next');
        Object.defineProperty(receiver, 'send', {value: () => 'changed'});
        return false;
      },
    };
    try { return [run(receiver, input), events]; }
    catch (error) { assert.equal(error, issue); return ['throw', events]; }
  }
  for (const first of [true, false]) for (const fault of ['', 'lookup', 'first', 'next', 'call'])
    assert.deepEqual(observeCall(recovered, first, fault), observeCall(original, first, fault), label);
}

// A spread receiver is evaluated once by its native member reference.
// Another call in the same method can still reuse a retained parameter.
async function checkMixed(level, alias) {
  const label = 'mixed-' + level + '-' + alias;
  const code = `export function run(make, source, tail, report) {
    try {
      ${alias ? 'const sink = report;' : ''}
      ${alias ? 'sink' : 'report'}.send(source, source.ok === true || source === 7 && tail.foo !== 0);
      return [...make().collect(source || {}), ...tail];
    } catch (e) { return report(e); }
  }`;
  const file = join(directory, label + '.js');
  const abc = file + '.abc';
  const output = join(directory, label);
  writeFileSync(file, code);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
    '--opt-level=' + level, '--output=' + abc, file]);
  execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts', ...host]);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
  const row = records.find(item => item.source_status !== 2);
  assert.equal(row.source_complete, true, JSON.stringify(row.source_failure));
  assert.equal(row.host_operations.call_receiver, 'fixtureCall');
  const recovered = await load('const fixtureCall = Reflect.apply;\n' + readFileSync(join(output, row.source), 'utf8'));
  const original = await load(code);
  function trace(run, value, fail) {
    const events = [];
    const report = err => events.push(['caught', err]);
    Object.defineProperty(report, 'send', {configurable: true, get() {
      events.push('lookup');
      return function (input, flag) { events.push(['send', this === report, input === value, flag]); };
    }});
    const tail = [3];
    Object.defineProperty(tail, 'foo', {get() {
      events.push('argument');
      delete report.send;
      if (fail) throw 'fault';
      return 2;
    }});
    const make = () => {
      events.push('make');
      const owner = {collect(x) { events.push(['collect', this === owner]); return [x]; }};
      return owner;
    };
    return [run(make, value, tail, report), events];
  }
  for (const input of [7, {ok: true}, {ok: false}]) for (const fail of [false, true])
    assert.deepEqual(trace(recovered, input, fail), trace(original, input, fail));
}

// A getter in an argument may replace the method after its lookup. The
// private array must reach the original method once, with its original base.
async function checkSavedSpread(level, computed, independent) {
  const name = 'spread-' + level + (computed ? '-computed' : '-named') + (independent ? '-direct' : '');
  const output = join(directory, name);
  const file = output + '.js';
  const abc = file + '.abc';
  const member = computed ? '[key]' : '.send';
  const code = `export function run(receiver, input, tail, key) {
    return receiver${member}(7, input?.value ?? 3, ...${independent ? 'tail' : 'input.tail'});
  }`;
  writeFileSync(file, code);
  execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
    '--opt-level=' + level, '--output=' + abc, file]);
  const original = await load(code);
  function trace(run, value, fault) {
    const events = [];
    const issue = {};
    function touch(name) {
      events.push(name);
      if (name === fault) throw issue;
    }
    const receiver = {get send() {
      touch('lookup');
      return function (...args) { touch('call'); return [this === receiver, ...args]; };
    }};
    const input = {get tail() { touch('tail'); return tail; }, get value() {
      touch('argument');
      Object.defineProperty(receiver, 'send', {value: () => touch('replacement')});
      return value;
    }};
    const tail = {*[Symbol.iterator]() { touch('start'); yield 2; touch('end'); yield 5; }};
    try { return [run(receiver, input, tail, 'send'), events]; }
    catch (error) { assert.equal(error, issue); return events; }
  }
  for (const hosted of [false, true]) {
    const path = output + (hosted ? '-hosted' : '-ordinary');
    execFileSync(engine, [abc, path, '--workers', '8', '--debug-artifacts', ...(hosted ? host : [])]);
    const {records} = JSON.parse(readFileSync(join(path, 'manifest.json')));
    const row = records.find(item => item.source_status !== 2);
    assert.equal(row.source_status, hosted || independent ? 0 : 5, JSON.stringify({name, failure: row.source_failure}));
    if (independent) assert.equal(row.host_operations, undefined);
    else if (hosted) assert.equal(row.host_operations.call_receiver, 'fixtureCall');
    const text = readFileSync(join(path, row.source ?? row.approximate_source), 'utf8');
    const recovered = await load((hosted ? 'const fixtureCall = Reflect.apply;\n' : '') + text);
    for (const value of [undefined, null, 0, 9])
      for (const fault of ['', 'lookup', 'argument', 'tail', 'start', 'end', 'call'])
        assert.deepEqual(trace(recovered, value, fault), trace(original, value, fault),
          JSON.stringify({name, hosted, value, fault}));
  }
}

try {
  for (const level of [0, 1, 2]) for (const computed of [false, true])
    for (const independent of [false, true]) await checkSavedSpread(level, computed, independent);
  for (const [entry, prefix] of Object.entries({
    normal: '',
    caught: 'try { globalThis.Math.abs(-1); } catch (e) { throw new Error(); }',
    enumeration: 'for (const key in {x: 1}) { String(key); }',
  })) {
    for (const level of [0, 1, 2]) for (const operator of ['||', '&&'])
      await checkDiscardedPredicate(level, operator, entry, prefix);
  }
  for (const level of [0, 1, 2]) for (const alias of [false, true]) await checkMixed(level, alias);
  let comparisons = 0;
  for (const [name, body] of Object.entries(cases)) {
    const source = `export function run(make,source,tail,report) { ${body} }`;
    const path = join(directory, `${name}.js`);
    writeFileSync(path, source);
    const original = await load(source);
    for (const level of [0, 1, 2]) {
      const abc = join(directory, `${name}-O${level}.abc`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, path]);
      const library = execFileSync(probe, ['--hosted-literal', abc], {encoding: 'utf8'});
      const hosted = exportSource(abc, join(directory, `${name}-O${level}-host`), host);
      const ordinary = exportSource(abc, join(directory, `${name}-O${level}-ordinary`));
      assert.equal(sourceBody(hosted), library);
      assert.equal(ordinary, hosted);
      if (name === 'caught' && level === 0) checkInvalidBindings(abc);
      const recovered = await load(hosted);
      for (const value of [0, 7]) {
        const originalTrace = observe(original, value, 0).trace;
        for (let fail = 0; fail <= originalTrace.length; ++fail) {
          assert.deepEqual(observe(recovered, value, fail), observe(original, value, fail),
            `${name}/O${level}/${value}/${fail}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} hosted array and receiver comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
