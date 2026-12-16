// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const asModule = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
const literal = id => `{ id: ${id}, type: 10003, params: [], bundleName: "phone", moduleName: "entry" }`;
const selected = `flag ? ${literal(17)} : ${literal(18)}`;
const observed = id => `{ id: ${id}, params: [(seen = ${id}), target.read(${id})] }`;

function finalized(argument, before = '') {
  return `export async function run(target, flag, onError) {
    let value, timer, seen;
    try {
      ${before}
      value = await target.send(${argument});
      timer = await target.schedule(value);
    } catch (error) {
      onError(error, seen);
    } finally {
      if (timer === undefined) await value?.close();
    }
    return timer;
  }`;
}

async function observe(run, flag, fault, noTimer) {
  const events = [], values = [];
  const faults = new Set([fault].flat());
  const markers = new Map(['send lookup', 'send call', 'send await', 'schedule lookup', 'schedule call',
    'schedule await', 'close lookup', 'close call', 'close await', 'catch', 'read'].map(site => [site, {site}]));
  const step = (name, value) => {
    events.push(name);
    if (faults.has(name)) throw markers.get(name);
    return value;
  };
  const waiting = async (name, value) => {
    await Promise.resolve();
    return step(name, value);
  };
  const held = {get close() {
    return step('close lookup', function () {
      assert.equal(this, held);
      step('close call');
      return waiting('close await');
    });
  }};
  const target = {
    get send() { return step('send lookup', function (object) {
      assert.equal(this, target);
      values.push([object.id, object.params]);
      step('send call');
      return waiting('send await', held);
    }); },
    get schedule() { return step('schedule lookup', function (value) {
      assert.equal(this, target);
      assert.equal(value, held);
      step('schedule call');
      return waiting('schedule await', noTimer ? undefined : 43);
    }); },
    read(id) { assert.equal(this, target); return step('read', id); },
  };
  try {
    const result = await run(target, flag, (error, seen) => {
      assert.equal(error, markers.get(error.site));
      values.push(['caught', error.site, seen]);
      step('catch');
    });
    return {events, values, result};
  } catch (error) {
    assert.equal(error, markers.get(error.site));
    return {events, values, rejected: error.site};
  }
}

const directory = mkdtempSync(join(process.cwd(), 'abcd-phased-literal-arm-staging-'));
let compared = 0;
try {
  const adverse = finalized(`flag ? ${observed(17)} : ${observed(18)}`);
  const late = adverse.replaceAll(/\(seen = (\d+)\), target\.read\(\d+\)/g, 'target.read($1), (seen = $1)');
  assert.notDeepEqual(await observe((await asModule(adverse)).run, true, 'read', false),
    await observe((await asModule(late)).run, true, 'read', false));
  const cases = {
    compound: finalized(selected),
    separate: finalized('argument', `const argument = ${selected};`),
    differentCatchStates: adverse,
  };
  for (const [name, text] of Object.entries(cases)) {
    const {run: original} = await asModule(text);
    const input = join(directory, `${name}.js`);
    writeFileSync(input, text);
    for (const opt of [0, 1, 2]) {
      const output = join(directory, `${name}-O${opt}`);
      execFileSync(compiler, ['--module', '--merge-abc', `--opt-level=${opt}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [`${output}.abc`, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      if (name === 'differentCatchStates' && opt === 0 && !record?.source_complete) {
        const causes = record?.source_failure?.causes ?? [];
        assert.ok(causes.some(({domain, value}) =>
          (domain === 'abcd::source::EvaluationError' && value === 10) ||
          (domain === 'abcd::source::CallReferenceError' && value === 1)));
        continue;
      }
      assert.ok(record?.source_complete || (name === 'differentCatchStates' && opt > 0 && record?.source_approximate), `${name} O${opt}: ${JSON.stringify(record?.source_failure)}`);
      const {run: recovered} = await asModule(readFileSync(join(output, record.source ?? record.approximate_source)));
      for (const flag of [false, true]) for (const noTimer of [false, true]) {
        const {events} = await observe(original, flag, undefined, noTimer);
        for (const fault of [undefined, ...events, ['schedule await', 'catch'], ['schedule await', 'close await'],
          ['schedule await', 'catch', 'close await']]) {
          assert.deepEqual(await observe(recovered, flag, fault, noTimer), await observe(original, flag, fault, noTimer),
            `${name} O${opt} ${flag} ${noTimer} ${fault}`);
          ++compared;
        }
      }
    }
  }
  console.log(`${compared} literal arm staging behavior comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
