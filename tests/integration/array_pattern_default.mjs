// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const work = mkdtempSync(join(process.cwd(), 'abcd-array-pattern-default-'));
const fixtures = {
  string: 'const [a, b = "other"] = input; return consume(a, b);',
  integer: 'const [a, b = 17] = input; return consume(a, b);',
  shared: 'const [a = 7, b = 7] = input; return consume(a, b);',
  distinct: 'const [a = 7, b = 8] = input; return consume(a, b);',
  alternating: 'const [a = 7, b = 8, c = 7, d = 8] = input; return consume(a, b, c, d);',
  live: 'const [a = 7, b = 7, c = 7, d = 7] = input; return consume(a, b, c, d, 7);',
  reusedScale: 'const [a, b, c, d = 64] = input; return [a, b, c, d / 64];',
  copiedScale: 'const [a, b, c, d = 32] = input; const scale = 32; return [a, b, c, d / scale];',
  otherScale: 'const [a, b, c, d = 32] = input; return [a, b, c, d / 16];',
  gap: 'const [a = 7, b, c = 7, d] = input; return consume(a, b, c, d);',
  fraction: 'const [a = 2.5, b = 2.5] = input; return consume(a, b);',
  text: 'const [a = "word", b = "word"] = input; return consume(a, b);',
  boolean: 'const [a, b = false] = input; return consume(a, b);',
  rest: 'const [a = "head", ...rest] = input; return consume(a, rest);',
  plain: 'const [a, b] = input; return consume(a, b);',
  discardDefault: "const [unused = fallback()] = input; return consume();",
  discardSecond: "const [first, unused = fallback(first)] = input; return consume(first);",
  caughtDiscard: "try { const [unused = fallback()] = input; } catch (error) { return consume(1); } return consume(2);",
  effectful: 'const [a, b = fallback()] = input; return consume(a, b);',
  repeatedCalls: 'const [a = fallback(7), b = fallback(7)] = input; return consume(a, b);',
  methodCall: 'const [a = fallback.make(3), b] = input; return consume(a, b);',
  nestedCalls: 'const [a = fallback.make(fallback(4)), b = fallback(9)] = input; return consume(a, b);',
  dependent: 'const [a, b = fallback(a)] = input; return consume(a, b);',
  computed: 'const [a = 7, b = fallback()] = input; return consume(a, b);',
};

const load = async source => (await import('data:text/javascript,' + encodeURIComponent(source))).run;
function observe(run, values, fault, invoke = (call, {input, consume, fallback}) => call(input, consume, fallback)) {
  const error = {}, closeError = {};
  const trace = [];
  function event(label) {
    trace.push(label);
    if (label === fault || (fault === 'both' && label === 'fallback')) throw error;
    if (fault === 'both' && label === 'return') throw closeError;
  }
  let index = 0;
  const iterator = {
    get next() {
      event('get next');
      return function () {
        assert.equal(this, iterator);
        const at = index++;
        event('next ' + at);
        if (fault === 'primitive step') return 0;
        return {
          get done() { event('done ' + at); return at >= values.length; },
          get value() { event('value ' + at); return values[at]; },
        };
      };
    },
    get return() {
      event('get return');
      return function () {
        assert.equal(this, iterator);
        event('return');
        return fault === 'primitive close' ? 0 : {};
      };
    },
  };
  const input = {[Symbol.iterator]() { event('iterate'); return iterator; }};
  function consume(...values) { event(['consume', ...values]); return values; }
  function fallback(value) { event('fallback'); return value ?? 'computed'; }
  Object.defineProperty(fallback, 'make', {get() {
    event('lookup');
    return function(value) {
      assert.equal(this, fallback);
      event('invoke');
      return value;
    };
  }});
  try {
    return {trace, result: invoke(run, {input, consume, fallback, event, error})};
  } catch (caught) {
    if (caught?.name === 'AssertionError') throw caught;
    return {trace, thrown: caught === error ? 'original' : caught === closeError ? 'close' : caught?.name};
  }
}

let comparisons = 0;
try {
  for (const [name, body] of Object.entries(fixtures)) {
    const source = `export function run(input, consume, fallback) { ${body} }`;
    const original = await load(source);
    const file = join(work, name + '.js');
    writeFileSync(file, source);
    for (const api of [17, 24]) for (const opt of [0, 1, 2]) {
      const output = join(work, `${name}-API${api}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=' + api,
        `--record-name=${name}`, `--opt-level=${opt}`, `--output=${abc}`, file]);
      execFileSync(engine, [abc, output, '--value-source', '--language-source', '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_complete || row.source_failure);
      assert.ok(record, JSON.stringify(records));
      assert.ok(record.source_complete, JSON.stringify(record));
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const values of [[], [undefined], [1], [undefined, undefined], [null, false], [0, ''], [1, 2, 3],
        [undefined, 2, undefined, 4], [1, undefined, 3, undefined], [null, 0, false, '']]) {
        for (const fault of ['', 'get next', 'next 1', 'done 1', 'value 0', 'value 1',
          'value 2', 'done 3', 'value 3', 'get return', 'return', 'primitive step', 'primitive close', 'fallback', 'lookup', 'invoke', 'both']) {
          assert.deepEqual(observe(recovered, values, fault), observe(original, values, fault),
            JSON.stringify({name, api, opt, values, fault}));
          ++comparisons;
        }
      }
    }
  }
  const assignments = {
    binding: `let value = input.before();
      try { [value] = input.values; return input.after(value); }
      catch (error) { return caught(value, error); }`,
    otherBindings: `let a = input.before(), b = input.second(), c = input.third();
      try { [a] = input.values; return input.after(a, b, c); }
      catch (error) { return caught(c, a, b, error); }`,
  };
  const invokeAssignment = (call, {input, event, error}) => {
    const before = {}, second = {}, third = {};
    const identities = new Map([[before, 'old'], [second, 'second'], [third, 'third'], [error, 'original error']]);
    const identify = value => identities.get(value) ?? (value instanceof TypeError ? 'TypeError' : value);
    const receiver = {
      before() { event('before'); return before; },
      second() { event('second'); return second; },
      third() { event('third'); return third; },
      get values() { event('get values'); return input; },
      after(...values) {
        assert.equal(this, receiver);
        event('after');
        return ['normal', ...values.map(identify)];
      },
    };
    return call(receiver, (...values) => ['caught', ...values.map(identify)]);
  };
  for (const [name, body] of Object.entries(assignments)) {
    const source = `export function run(input, caught) { ${body} }`;
    const original = await load(source);
    const file = join(work, `${name}.js`);
    writeFileSync(file, source);
    for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
      const output = join(work, `${name}-API${api}-O${opt}`), abc = output + '.abc';
      const options = ['--module', '--merge-abc', `--target-api-version=${api}`, `--opt-level=${opt}`];
      execFileSync(compiler, [...options, `--output=${abc}`, file]);
      execFileSync(engine, [abc, output, '--value-source', '--language-source', '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_complete || row.source_failure);
      assert.equal(record?.source_complete, true, JSON.stringify(record));
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const values of [[], [7], [undefined, 8]]) {
        for (const fault of ['', 'get values', 'iterate', 'get next', 'next 0', 'done 0', 'value 0',
          'get return', 'return', 'primitive close', 'primitive step', 'after']) {
          const expected = observe(original, values, fault, invokeAssignment);
          if (name === 'binding' && values[0] === 7) {
            // A failing step leaves the original binding. A failing close
            // sees the new binding even though the statement never returns.
            if (fault === 'next 0') assert.deepEqual(expected.result, ['caught', 'old', 'original error']);
            if (fault === 'return') assert.deepEqual(expected.result, ['caught', 7, 'original error']);
          }
          assert.deepEqual(observe(recovered, values, fault, invokeAssignment), expected,
            JSON.stringify({name, api, opt, values, fault}));
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} array pattern behavior comparisons`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
