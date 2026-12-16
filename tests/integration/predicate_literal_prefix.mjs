// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const asModule = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
const item = '{id:17, type:10003, params:[], bundleName:"phone", moduleName:"entry"}';
const picked = `context.pick(${item}.id) ?? ""`;
const cases = {
  nested: `return target.send(${picked});`,
  field: `state.out = target.send(${picked});`,
  chainedReceiver: `return target.send(gui.getContext().resourceManager.pick(${item}.id) ?? "");`,
  earlierRead: `const value = ${picked}; return target.send(value);`,
};

function fixture(body) {
  return `export function run(target, context, handle, state, gui) {
    try { ${body} } catch (error) { return handle(error); }
  }`;
}

function observe(run, pickedValue, fault) {
  const events = [], marker = {};
  const step = (name, value) => {
    events.push(name);
    if (name === fault) throw marker;
    return value;
  };
  const target = {get send() {
    return step('send lookup', function (value) {
      assert.equal(this, target);
      return step('send call', value);
    });
  }};
  const context = {get pick() {
    step('pick lookup');
    Object.defineProperty(target, 'send', {value(value) {
      assert.equal(this, target);
      return step('replacement', value);
    }});
    return function (id) {
      assert.equal(this, context);
      assert.equal(id, 17);
      return step('pick call', pickedValue);
    };
  }};
  const gui = {getContext() {
    assert.equal(this, gui);
    return step('get context', {get resourceManager() { return step('get resource manager', context); }});
  }};
  let saved;
  const state = {set out(value) { saved = step('set field', value); }};
  const result = run(target, context, error => {
    assert.equal(error, marker);
    return step('catch', marker);
  }, state, gui);
  return {events, saved, result: result === marker ? 'caught' : result};
}

const directory = mkdtempSync(join(process.cwd(), 'abcd-predicate-literal-prefix-'));
let compared = 0;
try {
  const {run: nested} = await asModule(fixture(cases.nested));
  const {run: earlier} = await asModule(fixture(cases.earlierRead));
  assert.notDeepEqual(observe(nested, 0), observe(earlier, 0));
  for (const [name, body] of Object.entries(cases)) {
    const text = fixture(body);
    const {run: original} = await asModule(text);
    const input = join(directory, `${name}.js`);
    writeFileSync(input, text);
    for (const api of [12, 24]) for (const opt of [0, 1, 2]) {
      const output = join(directory, `${name}-${api}-O${opt}`);
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [`${output}.abc`, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${output}: ${JSON.stringify(record?.source_failure)}`);
      const {run: recovered} = await asModule(readFileSync(join(output, record.source)));
      for (const value of [null, undefined, false, 0, 'present']) {
        const {events} = observe(original, value);
        for (const fault of [undefined, ...events]) {
          assert.deepEqual(observe(recovered, value, fault), observe(original, value, fault),
            `${name} API ${api} O${opt}, ${value}, ${fault}`);
          ++compared;
        }
      }
    }
  }
  console.log(`${compared} literal predicate prefix behavior comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
