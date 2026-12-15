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

try {
  let comparisons = 0;
  for (const [name, body] of Object.entries(cases)) {
    const source = `export function run(make,source,tail,report) { ${body} }`;
    const path = join(directory, `${name}.js`);
    writeFileSync(path, source);
    const original = await load(source);
    for (const level of [0, 2]) {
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
