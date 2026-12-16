// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, directory] = process.argv.slice(2);
const root = mkdtempSync(join(directory, 'selected-predicate-reference-'));
const moduleOf = text => import('data:text/javascript,' + encodeURIComponent(text));
const marker = new Error('injected effect');
const fixtures = [
  ['and', 'input.active && !validator.test(device?.info?.details?.type)'],
  ['conditional', 'input.active ? !validator.test(device?.info?.details?.type) : false'],
  ['chain', 'input.active && !validator.test(device?.info?.type) && input.after'],
  ['scalar', 'input.active && !validator.test(device.info)'],
  ['optional', '!validator.test(device?.info?.details?.type)'],
];

async function observe(run, active, depth, fault) {
  const log = [];
  const step = (name, value) => {
    log.push(name);
    if (name === fault) throw marker;
    return value;
  };
  const owner = {get resolve() {
    return step('outer get', function (value) {
      assert.equal(this, owner);
      return step('outer call', {then(resolve) { resolve(step('then', value)); }});
    });
  }};
  const validator = {get test() {
    return step('inner get', function (value) {
      assert.equal(this, validator);
      log.push(['argument', value && typeof value === 'object' ? 'info object' : value]);
      return step('inner call', value === 'restricted');
    });
  }};
  const input = {
    get active() {
      Object.defineProperty(owner, 'resolve', {value: () => step('replacement outer')});
      return step('active', active);
    },
    get after() { return step('after', 'after value'); },
  };
  const type = depth === 'restricted' ? 'restricted' : 'allowed';
  const device = depth === 'absent' ? null : {get info() {
    Object.defineProperty(validator, 'test', {value: () => step('replacement inner')});
    return step('info', depth === 'info-null' ? null : {
      get type() { return step('type', type); },
      get details() { return step('details', depth === 'details-null' ? null : {
        get type() { return step('type', type); },
      }); },
    });
  }};
  try { return {log, outcome: await run(owner, input, validator, device)}; }
  catch (error) {
    if (error === marker) return {log, outcome: 'injected'};
    if (error instanceof TypeError) return {log, outcome: 'TypeError'};
    throw error;
  }
}

let comparisons = 0;
try {
  for (const [name, expression] of fixtures) {
    const text = `export async function run(owner, input, validator, device) {
      return owner.resolve(${expression});
    }`;
    const original = await moduleOf(text);
    for (const opt of [0, 1, 2]) {
      const label = `${name}-O${opt}`;
      const input = join(root, `${label}.js`), abc = join(root, `${label}.abc`), output = join(root, label);
      writeFileSync(input, text);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.planned_source?.endsWith(`/${label}.mjs`));
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const source = readFileSync(join(output, record.source), 'utf8');
      const recovered = await moduleOf(source);
      for (const active of [false, 0, -0, NaN, '', undefined, null, true]) {
        for (const depth of ['absent', 'info-null', 'details-null', 'restricted', 'present']) {
          for (const fault of [null, 'outer get', 'active', 'inner get', 'info', 'details',
            'type', 'inner call', 'after', 'outer call', 'then']) {
            const expected = await observe(original.run, active, depth, fault);
            assert.deepEqual(await observe(recovered.run, active, depth, fault), expected,
              `${label} ${String(active)} ${depth} ${fault}`);
            ++comparisons;
          }
        }
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(JSON.stringify({comparisons}));
