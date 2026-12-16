// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const load = source => import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'));

async function checkTransitiveCompletion(dir) {
  const decoded = 'JSON.parse(value ?? "")';
  const nested = `${decoded}.extInfo?.applyConfigInfo ?? ""`;
  const variants = {
    nested: `outer.parse(${nested})`,
    deeper: `outer.parse(${decoded}.extInfo?.extra?.applyConfigInfo ?? "")`,
    laterArgument: `outer.parse(outer.head ?? "", ${nested})`,
    middleArgument: `outer.parse(outer.head ?? "", ${nested}, outer.tail ?? "")`,
    changingSnapshot: 'outer.parse(JSON.parse((stage = value) ?? "").extInfo?.applyConfigInfo ?? "")',
  };
  async function trace(run, input, fault) {
    const events = [];
    const failure = new Error('nested call');
    const event = (name, value) => {
      events.push(name);
      if (name === fault) throw failure;
      return value;
    };
    const pending = {get then() { return event('read then', resolve => resolve(input)); }};
    const ready = {};
    const inner = {get parse() {
      return event('read inner', function (text) {
        assert.equal(this, inner);
        event('call inner');
        const config = {get applyConfigInfo() { return event('configuration', text); }};
        return {get extInfo() {
          return event('extension', input == null ? input : {
            get extra() { return event('extra', config); },
            get applyConfigInfo() { return config.applyConfigInfo; },
          });
        }};
      });
    }};
    const outer = {
      get head() { return event('head', null); },
      get tail() { return event('tail', 'tail'); },
      get parse() {
        return event('read outer', function (...args) {
          assert.equal(this, outer);
          return event('call outer', args);
        });
      },
    };
    const intrinsic = globalThis.JSON;
    globalThis.JSON = inner;
    try {
      const result = await run(() => event('load', pending), outer, () => event('touch', ready), (stage, error) => {
        assert.equal(error, failure);
        events.push('catch');
        return stage === pending ? 'pending stage' : stage === ready ? 'ready stage' : stage;
      });
      return {events, result};
    } finally {
      globalThis.JSON = intrinsic;
    }
  }
  let checked = 0;
  for (const [name, expression] of Object.entries(variants)) {
    const source = `export async function run(load, outer, touch, error) {
      let stage;
      try { stage = load(); const value = await stage; stage = touch(); return ${expression}; }
      catch (e) { return error(stage, e); }
    }`;
    const input = join(dir, `${name}-completion.js`);
    writeFileSync(input, source);
    const original = (await load(source)).run;
    for (const opt of [0, 1, 2]) {
      const out = join(dir, `${name}-completion-O${opt}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--opt-level=${opt}`,
        `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      if (name === 'changingSnapshot') {
        assert.equal(record.source_failure?.call_reference?.kind, 1, `${name}/O${opt}`);
        assert.equal((await trace(original, 'value', 'read inner')).result, 'ready stage');
        assert.equal((await trace(original, 'value', 'call inner')).result, 'value');
        continue;
      }
      assert.ok(record?.source_complete, `${name}/O${opt}: ${JSON.stringify(record?.source_failure)}`);
      const recovered = (await load(readFileSync(join(out, record.source), 'utf8'))).run;
      for (const value of [null, undefined, 'value']) {
        const expected = await trace(original, value);
        for (const fault of [undefined, ...expected.events]) {
          assert.deepEqual(await trace(recovered, value, fault), await trace(original, value, fault),
            `${name}/O${opt}/${value}/${fault}`);
          ++checked;
        }
      }
    }
  }
  return checked;
}

const scratch = mkdtempSync(join(process.cwd(), 'abcd-phased-nested-predicate-scope-'));
try {
  console.log(`${await checkTransitiveCompletion(scratch)} nested predicate scope comparisons`);
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
