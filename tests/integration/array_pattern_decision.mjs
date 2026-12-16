// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, replayTest] = process.argv.slice(2);
const fixtures = {
  guarded: `export async function run(o, load, test, other) {
    if (o.enable && !o.skip && o.force) {
      [o.a, o.b] = await load(o.tag);
      if (test(o.a) && test(o.b)) return o;
    }
    return other;
  }`,
  'shared-result': `export async function run(o, load, test, other) {
    if (!o.enable || (o.skip && !o.force)) return other;
    let published;
    if (o.poll && (published = ([o.a, o.b] = await load(o.tag)), test(o.a))) return published;
    return other;
  }`,
  'nested-result': `export async function run(o, load, test, other) {
    if (o.poll) {
      const input = await load(o.tag);
      [o.a, o.b] = input;
      if (test(o.a) && test(o.b)) return input;
    }
    return other;
  }`,
};

async function observe(run, flags, length, fault, close) {
  const trace = [];
  const failure = {}, closeFailure = {}, other = {};
  const value = input => input === undefined ? 'undefined' : input;
  const note = (name, ...args) => {
    trace.push([name, ...args]);
    if (name === fault) throw failure;
  };
  let a, b, receiverReads = 0;
  const target = {
    get enable() { note('enable'); return flags[0]; },
    get skip() { note('skip'); return flags[1]; },
    get force() { note('force'); return flags[2]; },
    get poll() { note('poll'); return flags[3]; },
    get tag() { note('tag'); return 'target'; },
    get target() { note('target:' + receiverReads++); return this; },
    get key() { note('key'); return 'a'; },
    makeTarget() { note('make-target'); return this; },
    get a() { note('get:a'); return a; },
    get b() { note('get:b'); return b; },
    set a(items) { note('set:a', value(items)); a = items; },
    set b(items) { note('set:b', value(items)); b = items; },
  };
  let position = 0;
  const iterator = {
    get next() {
      note('get:next');
      return function () {
        assert.equal(this, iterator);
        const index = position++;
        note('next:' + index);
        return {
          get done() { note('done:' + index); return index >= length; },
          get value() { note('value:' + index); return index + 1; },
        };
      };
    },
    get return() {
      note('get:return');
      if (close === 'getter') throw closeFailure;
      if (close === 'null') return null;
      return function () {
        assert.equal(this, iterator);
        note('return');
        if (close === 'call') throw closeFailure;
        return close === 'primitive' ? 1 : {};
      };
    },
  };
  const input = {[Symbol.iterator]() { note('iterable'); return iterator; }};
  const load = tag => {
    note('load', tag);
    return {get then() {
      note('then');
      return (resolve, reject) => fault === 'rejection' ? reject(failure) : resolve(input);
    }};
  };
  const test = current => { note('test', value(current)); return current === 2 || flags[4]; };
  try {
    const returned = await run(target, load, test, other);
    trace.push(['returned', returned === target ? 'target' : returned === input ? 'input' :
      returned === other ? 'other' : returned]);
  } catch (error) {
    if (error?.name === 'AssertionError') throw error;
    trace.push(['thrown', error === failure ? 'original' : error === closeFailure ? 'close' : error?.name]);
  }
  return trace;
}

function observeCapturedPattern(run, length, fault, close) {
  const trace = [];
  const failure = new Error('iterator'), closeFailure = new Error('close');
  let readers = [];
  const read = get => {
    try { return get(); }
    catch (error) {
      assert.equal(error.name, 'ReferenceError');
      return 'uninitialized';
    }
  };
  const note = site => {
    trace.push([site, readers.map(read)]);
    if (site === fault) throw failure;
  };
  let next = 0;
  const iterator = {
    get next() {
      note('get-next');
      return function () {
        assert.equal(this, iterator);
        const at = next++;
        note(`next:${at}`);
        return {
          get done() { note(`done:${at}`); return at >= length; },
          get value() { note(`value:${at}`); return at + 1; },
        };
      };
    },
    get return() {
      note('get-return');
      if (close === 'lookup') throw closeFailure;
      if (close === 'missing') return undefined;
      return function () {
        assert.equal(this, iterator);
        note('return');
        if (close === 'call') throw closeFailure;
        return close === 'primitive' ? 1 : {};
      };
    },
  };
  const input = {[Symbol.iterator]() { note('acquire'); return iterator; }};
  const publish = (first, second) => { readers = [first, second]; note('publish'); };
  const reason = error => error === failure ? 'iterator' : error === closeFailure ? 'close' : error.name;
  try {
    const value = run(input, publish, error => trace.push(['handler', reason(error)]));
    trace.push(['result', value(), readers.map(read)]);
  } catch (error) {
    assert.notEqual(error.name, 'AssertionError');
    trace.push(['throw', reason(error), readers.map(read)]);
  }
  return trace;
}

async function compareCapturedPatterns(directory) {
  const cases = [
    ['captured-let', `publish(() => first, () => second);
      let [first, second] = input;
      return () => [first, second];`],
    ['captured-const-catch', `try {
        publish(() => first, () => second);
        const [first, second] = input;
        return () => [first, second];
      } catch (error) { handler(error); throw error; }`],
  ];
  let compared = 0;
  for (const optimization of [1, 2]) for (const [name, body] of cases) {
    const source = `export function run(input, publish, handler) { ${body} }`;
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(source));
    for (const api of [18, 24]) {
      const out = join(directory, `${name}-API${api}-O${optimization}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${optimization}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [out + '.abc', out, '--workers', '8', '--debug-artifacts']);
      const [record] = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.filter(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, out + ' ' + JSON.stringify(record?.source_failure ?? record?.source_printing));
      const {run: actual} = await import(pathToFileURL(join(out, record.source)));
      for (const length of [0, 1, 3])
        for (const fault of [undefined, 'publish', 'acquire', 'get-next', 'next:0', 'value:0', 'next:1', 'value:1', 'get-return', 'return'])
          for (const close of ['plain', 'missing', 'lookup', 'call', 'primitive']) {
            assert.deepEqual(observeCapturedPattern(actual, length, fault, close),
              observeCapturedPattern(original, length, fault, close), `${name}/API${api}/${length}/${fault}/${close}`);
            compared++;
          }
    }
  }
  assert.equal(compared, 1200);
  return compared;
}

async function compareReceiverPatterns(directory) {
  const cases = [
    ['receiver-method', 'export class Receiver { run(input) { [this.a, this.b] = input; } }', true],
    ['receiver-function', 'export function run(input) { [this.a, this.b] = input; }', true],
    ['receiver-computed', 'export function run(input, key) { [this[key], this.b] = input; }', true],
    ['receiver-getter', 'export function run(input) { [this.target.a, this.target.b] = input; }', true],
    ['receiver-key-getter', 'export function run(input) { [this.target[this.key], this.target.b] = input; }', true],
    ['receiver-call', 'export function run(input) { [this.makeTarget().a, this.target.b] = input; }', true],
    ['receiver-derived', 'export class Receiver extends Object { constructor(input) { [this.a, this.b] = input; super(); } }', false],
  ];
  const entry = module => module.Receiver ? module.Receiver.prototype.run : module.run;
  const observeReceiver = (run, receiver, length, fault, close) => observe(async (target, load) => {
    const input = await load(target.tag);
    const key = { [Symbol.toPrimitive]() { return target.tag === 'target' ? 'a' : 'b'; } };
    run.call(receiver === 'present' ? target : undefined, input, key);
    return target;
  }, [], length, fault, close);
  let compared = 0;
  for (const [name, source, complete] of cases) {
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    const expected = complete && entry(await import('data:text/javascript,' + encodeURIComponent(source)));
    for (const level of [0, 1, 2]) {
      const out = join(directory, `${name}-O${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [out + '.abc', out, '--workers', '8', '--debug-artifacts']);
      const [record] = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.filter(row => row.source_status !== 2);
      assert.equal(record?.source_complete, complete, out + ' ' + JSON.stringify(record?.source_failure ?? record?.source_causes));
      if (!complete) {
        assert.deepEqual(record.source_failure.causes.at(-1), {domain: 'abcd::source::CloseEntryError', value: 2}, out);
        continue;
      }
      const actual = entry(await import(pathToFileURL(join(out, record.source))));
      const faults = ['none', 'iterable', 'get:next', 'next:0', 'done:0', 'value:0', 'set:a',
        'next:1', 'done:1', 'value:1', 'set:b', 'target:0', 'target:1', 'key', 'make-target', 'get:return', 'return'];
      for (const receiver of ['present', 'absent']) for (const length of [0, 1, 3])
        for (const fault of faults) for (const close of ['plain', 'getter', 'call', 'primitive']) {
          const args = [receiver, length, fault, close];
          assert.deepEqual(await observeReceiver(actual, ...args), await observeReceiver(expected, ...args),
            `${out}/${args}`);
          ++compared;
        }
    }
  }
  console.log(JSON.stringify({receiverComparisons: compared}));
  return compared;
}

const directory = mkdtempSync(join(tmpdir(), 'abcd-array-pattern-decision-'));
try {
  if (replayTest) for (const level of [0, 1]) {
    const input = join(directory, 'setter-close.js');
    const binary = join(directory, `setter-close-O${level}.abc`);
    writeFileSync(input, 'export function run(input, target) { [target.left, target.right] = input; }');
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${binary}`, input]);
    execFileSync(replayTest, [binary], {stdio: 'inherit'});
  }

  let comparisons = await compareCapturedPatterns(directory);
  comparisons += await compareReceiverPatterns(directory);
  for (const [name, source] of Object.entries(fixtures)) {
    const file = join(directory, name + '.js');
    writeFileSync(file, source);
    const expected = (await import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'))).run;
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const out = join(directory, `${name}-API${api}-O${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${out}.abc`, file]);
      execFileSync(engine, [out + '.abc', out, '--workers', '8', '--debug-artifacts']);
      const [record] = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.filter(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, out + ' ' + JSON.stringify(record?.source_failure ?? record?.source_causes));
      const actual = (await import(pathToFileURL(join(out, record.source)))).run;
      const faults = ['none', 'enable', 'poll', 'tag', 'load', 'then', 'rejection',
        'iterable', 'get:next', 'next:0', 'done:0', 'value:0', 'set:a',
        'next:1', 'done:1', 'value:1', 'set:b', 'get:return', 'return', 'get:a', 'test'];
      for (const flags of [[0, 0, 1, 1, 1], [1, 1, 0, 0, 1], [1, 0, 1, 0, 1],
        [1, 0, 1, 1, 0], [1, 0, 1, 1, 1]]) {
        for (const length of [0, 1, 3]) for (const fault of faults)
          for (const close of ['plain', 'null', 'getter', 'call', 'primitive']) {
            const args = [flags, length, fault, close];
            assert.deepEqual(await observe(actual, ...args), await observe(expected, ...args),
              `${out}/${flags}/${length}/${fault}/${close}`);
            ++comparisons;
          }
      }
    }
  }
  console.log(JSON.stringify({comparisons}));
} finally {
  rmSync(directory, {recursive: true, force: true});
}
