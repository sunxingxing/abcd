// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const work = mkdtempSync(join(tmpdir(), 'abcd-optional-suspension-'));

async function observe(module, form, mode, fault) {
  const trace = [];
  const marker = {};
  const value = {};
  const event = (name, result) => {
    trace.push(name);
    if (fault === name) throw marker;
    return result;
  };
  const thenable = { get then() {
    event('get then');
    return function (resolve, reject) {
      assert.equal(this, thenable);
      event('then');
      if (mode === 'reject') reject(marker);
      else resolve(value);
    };
  } };
  const encode = result => result === marker ? 'marker' : result === value ? 'value' : result === thenable ? 'thenable' : result;
  const check = function (input, ...args) {
    assert.equal(this, hooks);
    assert.equal(input, value);
    if (args.length) assert.equal(args[0], 7);
    return event('call', mode === 'false' ? false : mode === 'value' ? value : thenable);
  };
  let current = () => assert.fail('method looked up before argument preparation');
  const hooks = {get check() { return event('lookup', current); }};
  const items = {
    get() {
      assert.equal(this, items);
      current = mode === 'missing' ? undefined : mode === 'null' ? null : mode === 'noncallable' ? 0 : check;
      return event('prepare', value);
    },
    add() { assert.equal(this, items); return event('extra', 7); },
  };
  const state = {
    get items() { return event('items', items); },
    get hooks() { return event('hooks', hooks); },
    get key() { return event('key', 'check'); },
    set open(next) { assert.equal(next, false); event('store'); },
    report(result) { assert.equal(this, state); trace.push(['report', encode(result)]); event('reported'); },
    caught(error) { assert.equal(this, state); trace.push(['caught', error === marker ? 'marker' : error.name]); return 'caught'; },
  };
  const run = module.make ? module.make(state) : () => module.run(state);
  let result;
  try {
    if (form === 'yield') {
      const generator = run();
      const first = generator.next();
      trace.push(['yielded', encode(first.value), first.done]);
      result = generator.next(value).value;
    } else if (form === 'sync') result = run();
    else {
      const operation = run();
      trace.push('returned promise');
      queueMicrotask(() => trace.push('external microtask'));
      result = await operation;
    }
    return {trace, result: encode(result)};
  } catch (error) {
    if (error !== marker && !(error instanceof TypeError)) throw error;
    return {trace, failure: error === marker ? 'marker' : error.name};
  }
}

try {
  const cases = [
    ['return', 'async function', 'return await state.hooks.check?.(value);'],
    ['branch', 'async function', 'const extra = state.items.add(); if (!(await state.hooks.check?.(value, extra))) state.open = false;'],
    ['computed', 'async function', 'const result = await state.hooks[state.key]?.(value); state.report(result); return result;'],
    ['protected', 'async function', 'try { return await state.hooks.check?.(value); } catch (error) { return state.caught(error); }'],
    ['yield', 'function*', 'const result = yield state.hooks.check?.(value); state.report(result); return result;'],
    ['sync', 'function', 'return state.hooks.check?.(value);'],
  ];
  let comparisons = 0;
  for (const [form, callable, body] of cases) for (const captured of [false, true])
    for (const api of [18, 24]) for (const opt of [0, 2]) {
      const label = `${form}-${captured}-${api}-O${opt}`;
      const statements = `const value = state.items.get(); ${body}`;
      const source = captured
        ? `export function make(state) { return ${callable} run() { ${statements} }; }`
        : `export ${callable} run(state) { ${statements} }`;
      const input = join(work, `${label}.mjs`);
      const abc = join(work, `${label}.abc`);
      const output = join(work, label);
      writeFileSync(input, source);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label}: ${JSON.stringify(record?.source_failure ?? record?.source_printing)}`);
      const expected = await import(pathToFileURL(input));
      const actual = await import(pathToFileURL(join(output, record.source)));
      for (const mode of ['missing', 'null', 'noncallable', 'value', 'false', 'thenable', 'reject'])
        for (const fault of [undefined, 'items', 'prepare', 'extra', 'hooks', 'key', 'lookup', 'call', 'get then', 'then', 'store', 'reported']) {
          assert.deepEqual(await observe(actual, form, mode, fault), await observe(expected, form, mode, fault),
            `${label}/${mode}/${fault}`);
          ++comparisons;
        }
    }
  console.log(`${comparisons} optional suspension behavior comparisons`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
