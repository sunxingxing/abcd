// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler, build] = process.argv.slice(2);
const root = mkdtempSync(join(build, 'for-of-entry-'));
const cases = {
  receiver: 'export class Collection { run() { for (const item of this) return item; return null; } }',
  'copied-receiver': `export class Collection {
    get first() {
      const input = this;
      try { for (const item of input) return item; } catch (error) { return error; }
      return null;
    }
  }`,
  'receiver-return': `export class Collection {
    run(items) { for (const item of items) if (item) return this; return null; }
  }`,
  'receiver-phi': `export class Collection {
    run(other, replace) {
      let input = this;
      if (replace) input = other;
      for (const item of input) return item;
      return null;
    }
  }`,
  'derived-method': `export class Collection extends Array {
    run() { for (const item of this) return item; return null; }
  }`,
  'before-super': `export class Collection extends Array {
    constructor() {
      for (const value of this) if (value) break;
      super();
    }
  }`,
  'after-super': `export class Collection extends Array {
    constructor() {
      super();
      let total = 0;
      for (const value of this) total += value;
      this.total = total;
    }
  }`,
  self: `export const run = function owned(read) {
    for (const item of owned) return read(item);
    return null;
  };`,
  'self-phi': `export const run = function owned(other, replace) {
    let input = owned;
    if (replace) input = other;
    for (const item of input) return item;
    return null;
  };`,
};

function traceConstructor(Collection, length, failure) {
  const thrown = {};
  const events = [];
  const visit = event => {
    events.push(event);
    if (event === failure) throw thrown;
  };
  let receiver;
  Object.defineProperty(Collection.prototype, Symbol.iterator, {configurable: true, get() {
    receiver = this;
    assert.equal(Object.getPrototypeOf(this), Collection.prototype);
    visit('iterator getter');
    return function () {
      assert.equal(this, receiver);
      visit('iterator call');
      let index = 0;
      return {
        next() {
          visit('next call');
          const value = ++index;
          return {get done() { visit('done'); return value > length; },
            get value() { visit('value'); return {valueOf() { visit('convert'); return value; }}; }};
        },
        return() { visit('return call'); return {}; },
      };
    };
  }});
  try {
    const result = new Collection();
    assert.equal(result, receiver);
    return {total: result.total, events};
  } catch (error) {
    if (error === thrown) return {error: 'exact thrown object', events};
    assert.ok(error instanceof ReferenceError);
    return {error: 'uninitialized receiver', events};
  }
}

function trace(module, name, length, replace, failure) {
  const target = module.Collection ? new module.Collection() : module.run;
  const alternate = {};
  const events = [];
  const thrown = {};
  const visit = (event, label) => {
    events.push([event, label]);
    if (event === failure) throw thrown;
  };
  for (const [iterable, label] of [[target, 'entry'], [alternate, 'alternate']]) {
    Object.defineProperty(iterable, Symbol.iterator, {configurable: true, get() {
      assert.equal(this, iterable);
      visit('iterator getter', label);
      return function () {
        assert.equal(this, iterable);
        visit('iterator call', label);
        let index = 0;
        const iterator = {
          get next() {
            visit('next getter', label);
            return function () {
              assert.equal(this, iterator);
              const current = index++;
              visit('next call', label);
              return {
                get done() { visit('done', label); return current >= length; },
                get value() { visit('value', label); return label; },
              };
            };
          },
          get return() {
            visit('return getter', label);
            return function () {
              assert.equal(this, iterator);
              visit('return call', label);
              return {};
            };
          },
        };
        return iterator;
      };
    }});
  }
  try {
    const value = name === 'copied-receiver' ? target.first
      : name === 'self' ? target(item => { visit('consume', item); return item; })
      : module.Collection ? target.run(alternate, replace) : target(alternate, replace);
    return {value: value === target ? 'exact receiver' : value === thrown ? 'exact caught object' : value, events};
  } catch (error) {
    assert.equal(error, thrown);
    return {threw: true, events};
  }
}

let comparisons = 0;
try {
  for (const [name, code] of Object.entries(cases)) {
    const input = join(root, name + '.js');
    const original = join(root, name + '.mjs');
    writeFileSync(input, code);
    writeFileSync(original, code);
    const expected = await import(pathToFileURL(original));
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
      const published = await import(pathToFileURL(join(output, record.source)));
      if (name === 'before-super' || name === 'after-super') {
        for (const length of [0, 2])
          for (const failure of [undefined, 'iterator getter', 'iterator call', 'next call', 'done',
            'value', 'convert', 'return call']) {
            const trace = traceConstructor(published.Collection, length, failure);
            assert.deepEqual(trace, traceConstructor(expected.Collection, length, failure), `${label} ${failure}`);
            if (name === 'before-super') assert.deepEqual(trace, {error: 'uninitialized receiver', events: []});
            ++comparisons;
          }
        continue;
      }
      for (const length of [0, 2])
        for (const replace of [false, true])
          for (const failure of [undefined, 'iterator getter', 'iterator call', 'next getter',
            'next call', 'done', 'value', 'return getter', 'return call', 'consume']) {
            assert.deepEqual(trace(published, name, length, replace, failure),
              trace(expected, name, length, replace, failure), `${label} ${failure} ${length} ${replace}`);
            ++comparisons;
          }
    }
  }
  console.log(`${comparisons} O0/O2 ABI entry iterator comparisons`);
} finally {
  rmSync(root, {recursive: true, force: true});
}
