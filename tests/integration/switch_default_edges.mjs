// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {copyFileSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, fixtures] = process.argv.slice(2);
const work = mkdtempSync(join(tmpdir(), 'abcd-switch-default-'));
try {
  const oracle = join(work, 'oracle.mjs');
  copyFileSync(join(fixtures, 'implicit_default.js'), oracle);
  const runner = join(work, 'runner.mjs');
  writeFileSync(runner, `
import {pathToFileURL} from 'node:url';
const m = await import(pathToFileURL(process.argv[2]));
const runs = [];
const fails = ['', 'box', 'second', 'value', 'fallback', 'alternate', 'kind',
    'enter', 'case0', 'case1', 'case2', 'otherCase', 'finish'];
for (const name of ['scalar','explicit','multiple','sharedFollow'])
for (const kind of [0,1,2,3,'1'])
for (const state of ['absent','null','missing','zero','value'])
for (const enter of [false,true])
for (const fail of fails) {
  const trace = [];
  const userError = new Error(fail);
  const step = (event, value) => {
    trace.push(event);
    if (event === fail) throw userError;
    return value;
  };
  const box = state === 'absent' ? undefined : state === 'null' ? null :
    {get value() { return step('value', state === 'missing' ? undefined : state === 'zero' ? 0 : 17); }};
  const obj = {
    get box() { return step('box', box); },
    get second() { return step('second', state === 'zero' ? null : box); },
    get fallback() { return step('fallback', 29); },
    get alternate() { return step('alternate', 31); },
    get kind() { return step('kind', kind); },
    get enter() { return step('enter', enter); },
  };
  const observe = value => value === box && typeof value === 'object' && value !== null ? 'original-box' :
    Array.isArray(value) ? value.map(observe) : value;
  for (const key of ['case0','case1','case2','otherCase','finish']) obj[key] = function(value) {
    if (this !== obj) throw new Error('receiver');
    const result = observe(value);
    step(key);
    trace.push(result);
    return result;
  };
  let result;
  try { result = {value:m[name](obj)}; } catch (error) {
    result = {throw:error === userError ? 'same' : error.name};
  }
  runs.push({trace,result});
}
console.log(JSON.stringify(runs, (_key,value) => value === undefined ? {$undefined:true} : value));
`);
  const run = path => spawnSync(process.execPath, [runner, path],
      {encoding: 'utf8', maxBuffer: 8 * 1024 * 1024, timeout: 20000});
  const expected = run(oracle);
  assert.equal(expected.status, 0, expected.stderr);
  const scenarios = JSON.parse(expected.stdout).length;
  assert.equal(scenarios, 2600);
  for (const opt of [0, 1, 2]) {
    for (const language of [false, true]) {
      const out = join(work, `o${opt}-${language}`);
      const abc = join(fixtures, `implicit_default-o${opt}.abc`);
      const flags = language ? ['--value-source', '--language-source'] : ['--value-source'];
      const exported = spawnSync(structure, [abc, out, '--workers', '8', '--debug-artifacts', ...flags],
          {encoding: 'utf8', timeout: 20000});
      assert.equal(exported.status, 0, exported.stderr);
      const records = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.filter(r => r.source_status !== 2);
      assert.equal(records.length, 1);
      assert.equal(records[0].source_status, 0, JSON.stringify(records[0]));
      const file = join(out, records[0].source);
      const actual = run(file);
      assert.equal(actual.status, 0, actual.stderr);
      assert.deepEqual(JSON.parse(actual.stdout), JSON.parse(expected.stdout));
      if (opt === 2) {
        const text = readFileSync(file, 'utf8');
        const scalar = text.slice(text.indexOf('let scalar ='), text.indexOf('let sharedFollow ='));
        const local = /default: \{\s+(result\d+ = result\d+;)/;
        assert.match(scalar, local);
        // A missing no-match transport must be observable on the non-null
        // path. A write hoisted past the switch must overwrite the chosen fallback.
        const deleted = scalar.replace(local, 'default: {');
        const ordinaryDefault = scalar.match(local)[1];
        const hoisted = deleted.replace(/\n(\s+switch \(value\d+ = arg0\.kind\))/, `\n  ${ordinaryDefault}\n$1`);
        // The original matched exit is separate from the new final
        // default. Removing that break incorrectly overwrites the fallback.
        const fallenThrough = scalar.replace(
            /(result\d+ = arg0\.fallback;)\s+break;(\s+}\s+default:)/, '$1$2');
        for (const [index, replacement] of [deleted, hoisted, fallenThrough].entries()) {
          assert.notEqual(replacement, scalar);
          const mutant = join(work, `mutant-${language}-${index}.mjs`);
          writeFileSync(mutant, text.replace(scalar, replacement));
          const observed = run(mutant);
          assert.equal(observed.status, 0, observed.stderr);
          assert.notEqual(observed.stdout, expected.stdout);
        }
      }
    }
  }
  console.log(`switch_default_edges: ${4 * scenarios} differential executions and six detected mutations`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
