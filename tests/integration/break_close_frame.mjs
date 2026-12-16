// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, oracle, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-break-close-frame-'));
const source = (secondExit, afterLoop, fields) => `
let tag = "ordinary tag";
export function writeTag(value) { tag = value; }
${fields ? `class Walker { ${fields}` : 'export function'} scan(left, right, observe) {
  try {
    for (const row of left) {
      const other = right.find(value => value.id === row.id);
      if (!other) break;
      if (row.status !== other.status) ${secondExit};
    }
    ${afterLoop ? 'observe(tag, null);' : ''}
  } catch (error) {
    observe(tag, error);
  }
  return 9;
}
${fields ? '} export function scan(left, right, observe) { return new Walker().scan(left, right, observe); }' : ''}
`;
const driver = `
var results = [];
var scan = globalThis.abcdOracleConstructor;
var shared = function () { "use sendable"; }.constructor;
for (var mode of ['success', 'exhausted', 'absent', 'getter', 'call', 'primitive',
                 'body', 'both', 'tail', 'mismatch', 'mismatch-call']) {
  var events = [], sentinel = {}, closeFault = {}, tailFault = {}, done = false;
  var iterable = {
    [Symbol.iterator]() {
      events.push('iterate');
      return {
        next() {
          events.push('next');
          if (done || mode === 'exhausted') return {done: true};
          done = true;
          return {done: false, value: {id: 'one', status: 1}};
        },
        get return() {
          events.push('get return');
          if (mode === 'getter' || mode === 'both') throw closeFault;
          if (mode === 'absent') return undefined;
          return function () {
            events.push('call return');
            if (mode === 'call' || mode === 'mismatch-call') throw closeFault;
            return mode === 'primitive' ? 0 : {};
          };
        }
      };
    }
  };
  var right = {find(match) {
    events.push('find');
    if (mode === 'body' || mode === 'both') throw sentinel;
    if (mode === 'mismatch' || mode === 'mismatch-call') {
      if (!match({id: 'one'})) throw 'receiver lost';
      return {status: 2};
    }
  }};
  try {
    var result = scan(iterable, right, (tag, error) => {
      events.push([tag === shared ? 'shared function' : tag,
        error === sentinel ? 'body fault' : error === closeFault ? 'close fault' :
        error === tailFault ? 'tail fault' : error === null ? 'after loop' : error.name]);
      if (mode === 'tail' && error === null) throw tailFault;
    });
    events.push(result);
  } catch (error) {
    events.push(['escaped', error === sentinel ? 'body fault' : error === closeFault ? 'close fault' : error.name]);
  }
  results.push([mode, events]);
}
globalThis.abcdOracleTrace = JSON.stringify(results);
`;

function compile(file, output, api, level, args = []) {
  execFileSync(compiler, [`--target-api-version=${api}`, `--opt-level=${level}`,
    `--output=${output}`, ...args, file]);
}

function observe(driverAbc, module) {
  const result = execFileSync(oracle, [driverAbc, module, 'fixture', 'scan'], {encoding: 'utf8'});
  const prefix = 'ABCD-ARK-TRACE ';
  const line = result.split('\n').find(line => line.startsWith(prefix));
  assert.ok(line, result);
  return JSON.parse(line.slice(prefix.length));
}

try {
  const driverPath = join(directory, 'driver.js');
  const driverAbc = join(directory, 'driver.abc');
  writeFileSync(driverPath, driver);
  compile(driverPath, driverAbc, 24, 0);
  let compared = 0;
  for (const [variant, exit, afterLoop, fields] of [
    ['instance', 'break', true, 'static single = new Walker();'],
    ['self', 'break', true, 'static type = Walker;'],
    ['break', 'break', false], ['break-then-call', 'break', true], ['break-return', 'return 7', true],
  ]) {
    const originalSource = join(directory, variant + '.js');
    writeFileSync(originalSource, source(exit, afterLoop, fields));
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const out = join(directory, `${variant}-${api}-O${level}`);
      const input = out + '.abc';
      const options = ['--module', '--merge-abc', '--record-name=fixture'];
      compile(originalSource, input, api, level, [...options, '--extension=js']);
      execFileSync(engine, [input, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, JSON.stringify(record));
      assert.equal(record.source_language, 'arkts');
      assert.equal(record.source_conditional_bindings, undefined);
      const published = join(out, record.source);
      const restored = out + '-restored.abc';
      compile(published, restored, api, level, [...options, '--extension=ts']);
      const expected = observe(driverAbc, input);
      const actual = observe(driverAbc, restored);
      assert.deepEqual(actual, expected, `${variant} API ${api} O${level}`);
      const expectedByMode = new Map(expected);
      assert.ok(expectedByMode.get('call').some(event => Array.isArray(event) &&
        event[0] === 'shared function' && event[1] === 'close fault'), JSON.stringify(expected));
      if (afterLoop) assert.ok(expectedByMode.get('tail').some(event => Array.isArray(event) &&
        event[0] === 'ordinary tag' && event[1] === 'tail fault'), JSON.stringify(expected));
      compared += expected.length;
    }
  }
  console.log(`Iterator close lexical frames: ${compared} Ark behavior comparisons passed`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
