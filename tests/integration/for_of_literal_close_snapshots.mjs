// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler, build] = process.argv.slice(2);
const root = mkdtempSync(join(build, 'for-of-literal-close-'));
const cases = {
  field: '{data: api.pack(value)}',
  prefix: '{head: api.prefix(value), data: api.pack(value)}',
  nested: '{head: api.prefix(value), data: {packed: api.pack(value)}}',
  changed: '{head: (handle = 1, api.prefix(value)), data: (handle = 2, api.pack(value))}',
  nullish: '{fixed: "tag", kind: 0, head: value ?? helper.fallback(), data: api.pack(value), tail: helper.tail()}',
  optional: '{fixed: "tag", kind: 0, head: helper.identity?.(value), data: api.pack(value), tail: helper.tail()}',
  postfixIncrement: '{fixed: "tag", data: api.pack(cursor++)}',
  postfixDecrement: '{fixed: "tag", head: value ?? helper.fallback(), data: api.pack(value), tail: helper.tail(cursor--)}',
};
const bindings = `let active;
export function use(observer) { active = observer; }
export const api = {
  get prefix() { return active.read('prefix', this); },
  get pack() { return active.read('pack', this); },
};`;

async function observe(run, module, failure, length, stop, failClose = false, occurrence = 1, select = false) {
  const events = [];
  const failed = {};
  const closeFailed = {};
  let matching = 0;
  const event = (name, ...args) => {
    events.push([name, ...args]);
    if (name === failure && ++matching === occurrence) throw failed;
  };
  let index = 0;
  const iterator = {
    get next() {
      event('next getter');
      return function () {
        assert.equal(this, iterator);
        const current = index++;
        event('next', current);
        return {get done() { event('done', current); return current >= length; },
          get value() { event('value', current); return current; }};
      };
    },
    get return() {
      event('return getter');
      return function () {
        assert.equal(this, iterator);
        event('return call');
        if (failClose) throw closeFailed;
        return {};
      };
    },
  };
  const items = {[Symbol.iterator]() { event('acquire'); return iterator; }};
  module.use({read(name, receiver) {
    assert.equal(receiver, module.api);
    event(name + ' getter');
    return function (value) {
      assert.equal(this, module.api);
      event(name + ' call', value);
      return [name, value];
    };
  }});
  const helper = {
    async load(item) { event('load', item); await 0; event('resume', item); return select ? null : item + 10; },
    fallback() { event('fallback'); return 17; },
    get identity() {
      event('identity getter');
      return select ? function (value) {
        assert.equal(this, helper);
        event('identity call', value);
        return value;
      } : undefined;
    },
    tail(value) { event('tail', value); return value ?? 31; },
    accept(row) {
      assert.equal(Object.getPrototypeOf(row), Object.prototype);
      for (const key of Object.keys(row)) {
        const properties = Object.getOwnPropertyDescriptor(row, key);
        assert.equal(properties.enumerable && properties.configurable && properties.writable, true);
      }
      event('accept', row);
      return !stop;
    },
    open() { event('open'); return 3; },
    write(handle, rows) { event('write', handle, rows); },
    close(handle) { event('close file', handle); },
    fail(handle, error) {
      assert.ok(error === failed || error === closeFailed);
      event('catch', handle, error === failed ? 'body' : 'close');
      return handle;
    },
    ok() { event('ok'); return true; },
  };
  return {result: await run(items, helper), events};
}

async function checkRetainedIterationArrays() {
  const first = '(helper.touch(), -(select ? helper.left : helper.right))';
  const fixtures = {
    returnArray: `for (const item of items) return [${first}, item];`,
    shareArray: `for (const item of items) {
      let saved;
      emit([(saved = -(select ? helper.left : helper.right)), (helper.observe(saved), item)], item);
    }`,
    asyncArray: `for await (const item of items) emit([${first}, item]);`,
    enumArray: `for (const name in items) emit([${first}, name]);`,
  };
  async function observeArray(run, name, select, failAt) {
    const events = [], values = [{id: 0}, {id: 1}], arrays = new Set();
    const failure = {};
    const step = (...event) => {
      events.push(event);
      if (events.length === failAt) throw failure;
    };
    const iterator = {
      index: 0,
      next() {
        const i = this.index++;
        step('next', i, this === iterator);
        return {
          get done() { step('done', i); return i === values.length; },
          get value() { step('value', i); return values[i]; },
        };
      },
      return() { step('close', this === iterator); return {}; },
    };
    const items = name === 'enumArray' ? {alpha: 1, beta: 2} :
      { [Symbol.iterator]() { step('acquire'); return iterator; } };
    const operand = side => {
      step('read', side);
      return {[Symbol.toPrimitive](hint) {
        step('convert', hint);
        return side === 'left' ? 1 : 2;
      }};
    };
    const helper = {
      touch() { step('touch'); },
      observe(value) { step('observe', value); },
      get left() { return operand('left'); },
      get right() { return operand('right'); },
    };
    const array = value => {
      assert.equal(Object.getPrototypeOf(value), Array.prototype);
      assert.equal(value.length, 2);
      assert.equal(arrays.has(value), false);
      arrays.add(value);
      for (const index of [0, 1]) {
        const {writable, configurable, enumerable} = Object.getOwnPropertyDescriptor(value, index);
        assert.ok(writable && configurable && enumerable);
      }
      if (name === 'enumArray') return [value[0], value[1]];
      const item = values.indexOf(value[1]);
      assert.ok(item >= 0);
      return [value[0], item];
    };
    const emit = (value, duplicate) => {
      if (name === 'shareArray') assert.equal(value[1], duplicate);
      step('emit', array(value));
    };
    try {
      const result = await run(items, helper, select, emit);
      return {events, result: result === undefined ? result : array(result)};
    } catch (error) {
      assert.equal(error, failure);
      return {events, threw: true};
    }
  }
  let count = 0;
  for (const [name, body] of Object.entries(fixtures)) {
    const code = `export async function run(items, helper, select, emit) { ${body} }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    const source = join(root, `retained-${name}.js`);
    writeFileSync(source, code);
    for (const level of [0, 1, 2]) {
      const label = `retained-${name}-O${level}`;
      const output = join(root, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (const select of [false, true]) {
        const normal = await observeArray(original, name, select, 0);
        for (let failAt = 0; failAt <= normal.events.length; ++failAt) {
          assert.deepEqual(await observeArray(run, name, select, failAt),
            await observeArray(original, name, select, failAt), `${label} ${select} ${failAt}`);
          ++count;
        }
      }
    }
  }
  console.log(`${count} retained iteration array identity and close comparisons`);
}

let comparisons = 0;
try {
  await checkRetainedIterationArrays();
  const bindingPath = join(root, 'api.mjs');
  writeFileSync(bindingPath, bindings);
  const originalBindings = await import(pathToFileURL(bindingPath));
  for (const [name, literal] of Object.entries(cases)) {
    const postfix = name === 'postfixIncrement' || name === 'postfixDecrement';
    const code = `import {api} from './api.mjs';
      export async function run(items, helper) {
        let handle = null;
        ${postfix ? 'let cursor = 0;' : ''}
        try {
          const rows = [];
          for (const item of items) {
            const value = await helper.load(item);
            const row = ${literal};
            if (!helper.accept(row)) return;
            rows.push(${postfix ? 'row, cursor' : 'row'});
          }
          handle = helper.open();
          helper.write(handle, rows);
        } catch (error) {
          if (handle) helper.close(handle);
          return helper.fail(handle, error);
        }
        return helper.ok();
      }`;
    const original = join(root, name + '.mjs');
    writeFileSync(original, code);
    const {run: expected} = await import(pathToFileURL(original));
    const input = join(root, name + '.js');
    writeFileSync(input, code);
    for (const level of [0, 1, 2]) {
      const label = `${name}-O${level}`;
      const output = join(root, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--value-source', '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const published = join(output, record.source);
      const publishedBindings = join(dirname(published), 'api.mjs');
      writeFileSync(publishedBindings, bindings);
      const outputBindings = await import(pathToFileURL(publishedBindings));
      const {run} = await import(pathToFileURL(published));
      for (const length of [0, 2])
        for (const stop of [false, true])
          for (const failClose of [false, true])
            for (const failure of [undefined, 'acquire', 'next getter', 'next', 'done', 'value',
              'load', 'resume', 'prefix getter', 'prefix call', 'pack getter', 'pack call',
              'accept', 'return getter', 'return call', 'open', 'write']) {
              const want = await observe(expected, originalBindings, failure, length, stop, failClose);
              assert.deepEqual(await observe(run, outputBindings, failure, length, stop, failClose),
                want, `${label} ${failure} ${length} ${stop} ${failClose}`);
              ++comparisons;
            }
      for (const failure of ['next', 'resume', 'prefix getter', 'prefix call', 'pack getter', 'pack call', 'accept']) {
        const want = await observe(expected, originalBindings, failure, 2, false, false, 2);
        assert.deepEqual(await observe(run, outputBindings, failure, 2, false, false, 2), want,
          `${label} second iteration ${failure}`);
        ++comparisons;
      }
      if (name === 'nullish' || name === 'optional' || name === 'postfixDecrement') {
        // The same imported receiver is evaluated after either path of the
        // preceding field. Earlier failures must bypass it and its snapshot.
        for (const select of [false, true])
          for (const failClose of [false, true])
            for (const failure of [undefined, 'fallback', 'identity getter', 'identity call',
              'pack getter', 'pack call', 'tail']) {
              const want = await observe(expected, originalBindings, failure, 2, false, failClose, 1, select);
              assert.deepEqual(await observe(run, outputBindings, failure, 2, false, failClose, 1, select),
                want, `${label} ${failure} ${failClose} ${select}`);
              ++comparisons;
            }
      }
      // Two throws reach the same handler with different live handle values.
      if (name === 'changed') {
        assert.equal((await observe(run, outputBindings, 'prefix getter', 2, false)).result, 1);
        assert.equal((await observe(run, outputBindings, 'pack call', 2, false)).result, 2);
      }
    }
  }
  console.log(`${comparisons} O0/O2 literal close snapshot comparisons`);
} finally {
  rmSync(root, {recursive: true, force: true});
}
