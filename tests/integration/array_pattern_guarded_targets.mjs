// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const bodies = {
  captured: `const set = () => { [target.values[index - offset], target.values[index]] = xs; };
    if (early) return set();
    let target = box;
    return set();`,
  escaped: `const set = () => { [target.values[index - offset], target.values[index]] = xs; };
    publish(set);
    let target = box;
    return set();`,
  plain: '[box.values[index - offset], box.values[index]] = xs;',
};
const load = async text => (await import('data:text/javascript,' + encodeURIComponent(text))).run;

const capturedBindings = {
  'sync-last': `export function run(values, prepare, publish) {
    let first, second;
    publish(() => second);
    [first, second] = values;
    return [first, second];
  }`,
  'async-first': `export async function run(values, prepare, publish) {
    let first, second;
    publish(() => first);
    [first, second] = await prepare(values);
    return [first, second];
  }`,
  'async-both': `export async function run(values, prepare, publish) {
    let first, second;
    publish(() => [first, second]);
    [first, second] = await prepare(values);
    return [first, second];
  }`,
  'async-tdz': `export async function run(values, prepare, publish, early) {
    const assign = async () => {
      let first;
      [first, second] = await prepare(values);
      return first;
    };
    if (early) return await assign();
    let second = 9;
    return [await assign(), second];
  }`,
};

async function observeCaptured(run, length, fault, early) {
  const events = [];
  const failed = new Error('before close');
  const closeFailed = new Error('during close');
  let captured;
  const visit = (event, value) => {
    events.push(event);
    if (captured) events.push(['binding', captured()]);
    if (event === fault) throw event === 'return' ? closeFailed : failed;
    return value;
  };
  const values = {[Symbol.iterator]() {
    visit('acquire');
    let index = 0;
    const iterator = {
      get next() {
        visit('read next');
        return function () {
          assert.equal(this, iterator);
          const at = index++;
          visit(`next ${at}`);
          return {
            get done() { return visit(`done ${at}`, at >= length); },
            get value() { return visit(`value ${at}`, at + 1); },
          };
        };
      },
      get return() {
        visit('read return');
        if (fault === 'absent') return undefined;
        return function () {
          assert.equal(this, iterator);
          return visit('return', fault === 'primitive' ? 0 : {});
        };
      },
    };
    return iterator;
  }};
  try {
    const value = await run(values, value => visit('prepare', value), reader => {
      events.push('publish');
      captured = reader;
    }, early);
    return {events, value, binding: captured?.()};
  } catch (error) {
    if (error instanceof assert.AssertionError) throw error;
    const thrown = error === failed ? 'before close' : error === closeFailed ? 'during close' : error.name;
    return {events, thrown, binding: captured?.()};
  }
}

async function checkOuterCatch(directory) {
  const source = `export async function run(input, prepare, failed) {
    let first = input, second = 2;
    try { [first, second] = await prepare(input); }
    catch (error) { failed(error, first, second); }
    return [first, second];
  }`;
  const input = join(directory, 'outer-catch.js');
  writeFileSync(input, source);
  const original = await load(source);
  const incoming = {};
  const elements = [{value: 'first'}, {value: 'second'}];
  const earlyFailure = {};
  const closeFailure = {};
  async function observe(run, length, fault) {
    const events = [];
    const hit = (at, value) => {
      events.push(at);
      if (at === fault) throw at === 'get return' || at === 'return' ? closeFailure : earlyFailure;
      return value;
    };
    const iterable = {[Symbol.iterator]() {
      hit('acquire');
      let step = 0;
      const iterator = {
        get next() {
          hit('get next');
          return function () {
            assert.equal(this, iterator);
            const index = step++;
            hit(`next ${index}`);
            return {
              get done() { return hit(`done ${index}`, index >= length); },
              get value() { return hit(`value ${index}`, elements[index]); },
            };
          };
        },
        get return() {
          hit('get return');
          if (fault === 'return absent') return undefined;
          return function () {
            assert.equal(this, iterator);
            return hit('return', fault === 'return primitive' ? 0 : {});
          };
        },
      };
      return iterator;
    }};
    const classify = v => v === incoming ? 'incoming' : v === elements[0] ? 'first' :
      v === elements[1] ? 'second' : v;
    const result = await run(incoming, value => {
      assert.equal(value, incoming);
      return hit('prepare', iterable);
    }, (error, first, second) => {
      const kind = error === earlyFailure ? 'before close' :
        error === closeFailure ? 'during close' : error.name;
      events.push([kind, classify(first), classify(second)]);
    });
    return {events, result: result.map(classify)};
  }
  let count = 0;
  for (const api of [18, 24]) for (const level of [0, 1, 2]) {
    const output = join(directory, `outer-catch-api${api}-O${level}`);
    const abc = output + '.abc';
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
      `--opt-level=${level}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
    const record = records.find(item => item.source_status !== 2);
    assert.ok(record?.source_complete, JSON.stringify(record?.source_failure));
    const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
    for (const length of [0, 1, 3]) for (const fault of [undefined, 'prepare', 'acquire',
      'get next', 'next 0', 'done 0', 'value 0', 'next 1', 'done 1', 'value 1',
      'get return', 'return', 'return absent', 'return primitive']) {
      assert.deepEqual(await observe(recovered, length, fault), await observe(original, length, fault),
        `API ${api}, O${level}, length ${length}, ${fault}`);
      ++count;
    }
  }
  return count;
}

function observe(run, count, failure, close, early) {
  const events = [];
  const thrown = {};
  const closeFault = {};
  const hit = (site, value) => {
    events.push(site);
    if (site === failure) throw thrown;
    return value;
  };
  const values = {};
  const target = {};
  let accesses = 0;
  for (const key of ['3', '5'])
    Object.defineProperty(target, key, {set(value) {
      assert.equal(this, target);
      hit('set ' + key);
      values[key] = value;
    }});
  const box = {get values() { return hit('base ' + accesses++, target); }};
  const offset = {[Symbol.toPrimitive]() { return hit('key', 2); }};
  const xs = {[Symbol.iterator]() {
    hit('acquire');
    let index = 0;
    const iterator = {
      get next() {
        hit('get next');
        return function() {
          assert.equal(this, iterator);
          const at = index++;
          hit('next ' + at);
          return {
            get done() { return hit('done ' + at, at >= count); },
            get value() { return hit('value ' + at, 11 + at); },
          };
        };
      },
      get return() {
        hit('get return');
        if (close === 'absent') return undefined;
        if (close === 'lookup error') throw closeFault;
        if (close === 'not callable') return 1;
        return function() {
          assert.equal(this, iterator);
          hit('return');
          if (close === 'call error') throw closeFault;
          return close === 'primitive' ? 0 : {};
        };
      },
    };
    return iterator;
  }};
  let completion;
  try {
    completion = run(xs, box, 5, offset, early, callback => { if (early) callback(); });
  } catch (error) {
    completion = error === thrown ? 'input error' : error === closeFault ? 'close error' : error.name;
  }
  return {events, values, completion};
}

async function checkModuleBindings(directory) {
  let serial = 0;
  async function observeModule(text, count, fault) {
    const events = [];
    const sentinel = {};
    const visit = name => {
      events.push(name);
      if (name === fault) throw sentinel;
    };
    globalThis.patternSource = {
      [Symbol.iterator]() {
        let index = 0;
        return {
          next() {
            const n = index++;
            visit('next' + n);
            return {done: n >= count, get value() { visit('read' + n); return n + 2; }};
          },
          return() { visit('close'); return {}; },
        };
      },
    };
    try {
      const mod = await import('data:text/javascript,' + encodeURIComponent(text) + '#' + ++serial);
      return {events, exports: {...mod}};
    } catch (error) {
      assert.equal(error, sentinel);
      return {events, threw: true};
    } finally {
      delete globalThis.patternSource;
    }
  }
  let checked = 0;
  for (const [name, source] of Object.entries({
    named: 'export const [first, second, third] = patternSource;',
    alias: 'let [x = 10, y] = patternSource; export {x as first, y as last};',
    fallback: 'export let [a, b = 7] = patternSource;',
    primary: 'const [a, b] = patternSource; export {a as default, b};',
  })) {
    const file = join(directory, name + '.js');
    writeFileSync(file, source);
    for (const level of [0, 1, 2]) {
      const output = join(directory, name + level);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        '--opt-level=' + level, '--output=' + output + '.abc', file]);
      execFileSync(engine, [output + '.abc', output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(item => item.source_status !== 2);
      assert.equal(record.source_status, 0, name + level + JSON.stringify(record.source_failure));
      const recovered = readFileSync(join(output, record.source), 'utf8');
      for (const count of [0, 1, 2, 4]) for (const fault of ['', 'next1', 'read1', 'close']) {
        assert.deepEqual(await observeModule(recovered, count, fault), await observeModule(source, count, fault),
          JSON.stringify({name, level, count, fault}));
        checked++;
      }
    }
  }
  return checked;
}

const directory = mkdtempSync(join(tmpdir(), 'abcd-array-pattern-guarded-targets-'));
let comparisons = 0;
try {
  comparisons += await checkModuleBindings(directory);
  comparisons += await checkOuterCatch(directory);
  for (const [name, source] of Object.entries(capturedBindings)) {
    const original = await load(source);
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const output = join(directory, `${name}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(item => item.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${level}: ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const early of name === 'async-tdz' ? [false, true] : [false]) {
        for (const length of [0, 1, 2, 3]) {
          for (const fault of [undefined, 'prepare', 'next 1', 'done 1', 'value 1',
            'read return', 'return', 'primitive', 'absent']) {
            assert.deepEqual(await observeCaptured(recovered, length, fault, early),
              await observeCaptured(original, length, fault, early),
              `${name}/O${level}/${length}/${fault}/${early}`);
            ++comparisons;
          }
        }
      }
    }
  }
  for (const [name, body] of Object.entries(bodies)) {
    const text = `export function run(xs, box, index, offset, early, publish) { ${body} }`;
    const original = await load(text);
    if (name !== 'plain') {
      const early = observe(original, 3, undefined, 'object', true);
      assert.deepEqual(early, {
        events: ['acquire', 'get next', 'get return', 'return'], values: {}, completion: 'ReferenceError',
      });
    }
    const input = join(directory, name + '.js');
    writeFileSync(input, text);
    for (const level of [0, 1, 2]) {
      const output = join(directory, `${name}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(item => item.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${level}: ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const count of [0, 1, 3]) {
        for (const failure of [undefined, 'acquire', 'get next', 'base 0', 'base 1', 'key', 'set 3', 'set 5',
          'next 0', 'next 1', 'done 0', 'done 1', 'value 0', 'value 1', 'get return', 'return']) {
          for (const close of ['object', 'absent', 'not callable', 'primitive', 'lookup error', 'call error']) {
            for (const early of name === 'plain' ? [false] : [false, true]) {
              assert.deepEqual(observe(recovered, count, failure, close, early),
                observe(original, count, failure, close, early),
                `${name}/O${level}, count ${count}, ${failure}, ${close}, early ${early}`);
              ++comparisons;
            }
          }
        }
      }
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
console.log(`${comparisons} array target and guarded close behavior comparisons`);
