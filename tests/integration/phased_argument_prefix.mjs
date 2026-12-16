// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const load = async text =>
  (await import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'))).run;

function fixture(awaitCall) {
  return `export async function run(log, object, tag, onError, namespace) {
    try {
      const result = ${awaitCall ? 'await ' : ''}log.debug(
        namespace.getInstance().getSession(), tag, object.data.bundle.feature?.key);
      await log.wait();
      const test = !result;
      return test && log.ok() ? log.use(test) : log.other();
    } catch (error) { return onError(error); }
  }`;
}

async function observe(run, awaitCall, callValue, feature, fault) {
  const events = [], marker = {}, session = {}, tag = {};
  const at = (event, value) => {
    events.push(event);
    if (fault === event) throw marker;
    return value;
  };
  const log = {
    get debug() {
      at('callee');
      return function (actualSession, actualTag, key) {
        assert.equal(this, log);
        assert.equal(actualSession, session);
        assert.equal(actualTag, tag);
        assert.equal(key, feature === 'object' ? 17 : undefined);
        at('call');
        if (fault === 'call rejection') return Promise.reject(marker);
        return awaitCall ? Promise.resolve(callValue) : callValue;
      };
    },
    async wait() {
      assert.equal(this, log);
      at('wait');
      await Promise.resolve();
      at('resume');
    },
    ok() { return at('later test', true); },
    use(test) { return at('use', test); },
    other() { return at('other', 0); },
  };
  const instance = {
    getSession() { assert.equal(this, instance); return at('session call', session); },
  };
  const namespace = {
    getInstance() {
      assert.equal(this, namespace);
      Object.defineProperty(log, 'debug', {
        value() { assert.fail('callee read after the first argument'); },
      });
      return at('instance call', instance);
    },
  };
  const object = {get data() { return at('data', {bundle: {
    get feature() {
      return at('feature', feature === 'object' ? {get key() { return at('key', 17); }} :
        feature === 'null' ? null : undefined);
    },
  }}); }};
  const result = await run(log, object, tag, error => {
    assert.equal(error, marker);
    events.push('catch');
    return 'caught';
  }, namespace);
  return {result, events};
}

const directory = mkdtempSync(join(process.cwd(), 'abcd-phased-argument-prefix-'));
let compared = 0;
try {
  for (const awaitCall of [true, false]) {
    const text = fixture(awaitCall);
    const original = await load(text);
    const stem = awaitCall ? 'awaited' : 'retained';
    const input = join(directory, stem + '.js');
    writeFileSync(input, text);
    for (const opt of [0, 1, 2]) {
      const output = join(directory, `${stem}-O${opt}`);
      execFileSync(compiler, ['--module', '--merge-abc', `--opt-level=${opt}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [`${output}.abc`, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${stem} O${opt} ${JSON.stringify(row?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, row.source), 'utf8'));
      const faults = [undefined, 'callee', 'instance call', 'session call', 'data', 'feature', 'key',
        'call', 'wait', 'resume', 'later test', 'use', 'other'];
      if (awaitCall) faults.push('call rejection');
      for (const value of [0, 1]) for (const feature of ['null', 'undefined', 'object']) for (const fault of faults) {
        const inputs = [awaitCall, value, feature, fault];
        assert.deepEqual(await observe(recovered, ...inputs), await observe(original, ...inputs),
          `${stem} O${opt} ${value} ${feature} ${fault}`);
        ++compared;
      }
    }
  }
  console.log(`${compared} argument-prefix behavior comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
