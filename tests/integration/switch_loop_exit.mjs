// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {copyFileSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, fixtures] = process.argv.slice(2);
const work = mkdtempSync(join(tmpdir(), 'abcd-switch-loop-exit-'));
try {
  const oracle = join(work, 'oracle.mjs');
  copyFileSync(join(fixtures, 'dispatch.js'), oracle);
  const runner = join(work, 'runner.mjs');
  writeFileSync(runner, `
import {pathToFileURL} from 'node:url';
const methods = await import(pathToFileURL(process.argv[2]));
const callable = () => {};
const runs = [];
for (const name of ['throwDefault', 'returnDefault', 'breakOuter'])
for (const input of [[], ['s'], [null, callable], [3], ['s', 3, callable], ['s', null, 't']])
for (const failure of ['', 'convert', 'normalize', 'error', 'finish']) {
  const trace = [];
  const injected = new Error(failure);
  const defaultError = new Error('default');
  const observe = value => value === callable ? 'function' :
      value === defaultError ? 'default error value' : Array.isArray(value) ? value.map(observe) : value;
  const hooks = {};
  for (const key of ['convert', 'normalize', 'error', 'finish']) {
    hooks[key] = function (value) {
      if (this !== hooks) throw new Error('wrong receiver');
      trace.push([key, observe(value)]);
      if (failure === key) throw injected;
      if (key === 'convert') return {value};
      if (key === 'normalize') return value?.value ?? 'normalized';
      if (key === 'error') return defaultError;
      return value;
    };
  }
  let result;
  try { result = {returned: observe(methods[name](input, hooks))}; }
  catch (error) {
    result = {thrown: error === injected ? 'injected' : error === defaultError ? 'default' : error.message};
  }
  runs.push({name, trace, result});
}
console.log(JSON.stringify(runs));
`);
  const run = file => spawnSync(process.execPath, [runner, file], {encoding: 'utf8', timeout: 10000});
  const expected = run(oracle);
  assert.equal(expected.status, 0, expected.stderr);
  const cases = JSON.parse(expected.stdout);
  assert.equal(cases.length, 90);
  for (const opt of [0, 1, 2]) {
    const out = join(work, `o${opt}`);
    const exported = spawnSync(structure, [join(fixtures, `dispatch-o${opt}.abc`), out,
      '--workers', '8', '--debug-artifacts'], {encoding: 'utf8', timeout: 10000});
    assert.equal(exported.status, 0, exported.stderr);
    const records = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.filter(r => r.source_status !== 2);
    assert.equal(records.length, 1);
    assert.equal(records[0].source_status, 0, JSON.stringify(records[0]));
    const actual = run(join(out, records[0].source));
    assert.equal(actual.status, 0, actual.stderr);
    assert.deepEqual(JSON.parse(actual.stdout), cases);
  }
} finally {
  rmSync(work, {recursive: true, force: true});
}
