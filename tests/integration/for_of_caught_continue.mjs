// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-caught-continue-'));
const source = ['observed', 'swallowed'].map(name => `
export async function ${name}(items, sink, caught) {
  for (const item of items) {
    try {
      const result = CaughtContinueReceiver.log(item.value ?? "fallback");
      if (result) await sink(result);
    } ${name === 'observed' ? 'catch (error) { caught(error); continue; }' : 'catch {}'}
  }
}`).join('\n');
const load = text => import('data:text/javascript,' + encodeURIComponent(text));

async function observe(run, fault, catchThrows, length) {
  const events = [];
  const marker = new Error('body');
  const catchError = new Error('catch');
  const step = event => {
    if (event === fault && !events.includes(event)) {
      events.push(event);
      throw marker;
    }
    events.push(event);
  };
  const receiver = {
    get log() {
      step('member');
      return function (arg) {
        assert.equal(this, receiver);
        step('invoke');
        events.push(arg);
        return arg;
      };
    },
  };
  Object.defineProperty(globalThis, 'CaughtContinueReceiver', {
    configurable: true,
    get() { step('receiver'); return receiver; },
  });
  let index = 0;
  const iterator = {
    get next() {
      step('next getter');
      return function () {
        assert.equal(this, iterator);
        step('next');
        if (index === length) return {done: true};
        const value = [null, undefined, 'value'][index++];
        return {done: false, value: {get value() { step('argument'); return value; }}};
      };
    },
    return() { assert.equal(this, iterator); step('close'); return {}; },
  };
  try {
    await run({[Symbol.iterator]() { step('acquire'); return iterator; }},
      async () => { step('await'); }, error => {
        assert.equal(error, marker);
        step('catch');
        if (catchThrows) throw catchError;
      });
    return {events};
  } catch (error) {
    assert.ok(error === marker || error === catchError, error);
    return {events, error: error.message};
  } finally {
    delete globalThis.CaughtContinueReceiver;
  }
}

try {
  const reference = await load(source);
  const input = join(directory, 'caught-continue.js');
  writeFileSync(input, source);
  for (const api of [12, 18]) for (const level of [0, 1, 2]) {
    const label = `api${api}-O${level}`;
    const output = join(directory, label);
    const abc = output + '.abc';
    execFileSync(compiler, ['--extension=js', '--module', '--merge-abc',
      `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, `${label} ${JSON.stringify(record?.source_failure)}`);
    const actual = await load(readFileSync(join(output, record.source), 'utf8'));
    for (const name of Object.keys(reference)) for (const length of [0, 1, 3]) {
      for (const fault of [undefined, 'acquire', 'next getter', 'next', 'receiver', 'member', 'argument', 'invoke', 'await']) {
        for (const catchThrows of [false, true]) {
          const args = [fault, catchThrows, length];
          assert.deepEqual(await observe(actual[name], ...args), await observe(reference[name], ...args),
            `${label}/${name}/${args.join('/')}`);
        }
      }
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
