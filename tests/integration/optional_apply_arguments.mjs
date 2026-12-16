// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const work = mkdtempSync(join(tmpdir(), 'abcd-optional-apply-'));
const fixtures = {
  member: 'return obj.method?.(...input());',
  computed: 'return obj[key()]?.(5, ...input(), 7);',
  chained: 'return obj.method?.(...input()).field;',
  outer: 'return obj.method?.(...input()).finish(3);',
  discarded: 'obj.method?.(...input()); return 10;',
  optionalBase: 'return obj?.method(...input());',
  ordinary: 'return obj.method(...input());',
  conditionalArguments: 'return obj.method?.(key(), ...input());',
  protected: 'try { return obj.method?.(key(), ...input()); } catch (error) { return error; }',
  twoSpreads: 'return obj.method?.(...input(), key(), ...input());',
  loopReturn: 'for (const item of [obj]) return item.method?.(key());',
  loopContinue: 'for (const item of [obj]) { if (!item) continue; return item.method?.(); }',
  loopThrow: 'for (const item of [obj]) throw item.method?.(key());',
  paired: 'let a, b; if (obj) { a = obj.method?.(); b = obj.method?.(key()); } return [a, b];',
  initialized: 'let a = 3, b = 8; if (obj) { a = obj.method?.(key()); b = obj.method?.(); } return [a, b];',
  independent: 'let a, b; if (obj) { a = key(); b = obj.method?.(key()); } return [a, b];',
};
const load = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));

function observe(module, mode, length, fail) {
  const trace = [];
  const token = new Error(fail);
  const step = (name, value) => {
    trace.push(name);
    if (name === fail) throw token;
    return value;
  };
  const result = {
    get field() { return step('field', 42); },
    finish(value) { return step('finish', [this === result, value]); },
  };
  const obj = mode === 'null base' ? null : {};
  if (obj) Object.defineProperty(obj, 'method', {
    configurable: true,
    get() {
      step('method');
      if (mode === 'undefined method') return undefined;
      if (mode === 'null method') return null;
      if (mode === 'bad method') return 17;
      return function(...args) {
        trace.push(['call', this === obj, args]);
        return step('callee', result);
      };
    },
  });
  const iterable = {
    get [Symbol.iterator]() {
      return step('iterator getter', function() {
        trace.push(['iterator receiver', this === iterable]);
        let i = 0;
        return {
          next() {
            step('next');
            const index = i++;
            return {get done() { return step('done', index >= length); },
              get value() { return step('value', 2 * index); }};
          },
          return() { step('return'); return {done: true}; },
        };
      });
    },
  };
  function input() {
    step('input');
    // The original Reference is obtained before argument evaluation. A second
    // getter lookup would observe a different method.
    if (obj) Object.defineProperty(obj, 'method', {value() { return step('replacement'); }});
    return iterable;
  }
  const describe = value => Array.isArray(value) ? value.map(describe) : value === token ? 'original exception' :
    value === result ? 'result object' : value instanceof Error ? value.constructor.name : value;
  let outcome;
  try { outcome = ['return', describe(module.run(obj, () => step('key', 'method'), input))]; }
  catch (error) { outcome = ['throw', describe(error)]; }
  return {outcome, trace};
}

const catchFixtures = {
  branched: `export function run(receiver, left, right, tail) {
    let state;
    try {
      if (left) state = tail(right);
      else if (right) state = tail(left);
      receiver.action?.(left, right);
      tail(state);
    } catch (error) { return [state, error]; }
    return state;
  }`,
  suspended: `export async function run(receiver, left, right, tail) {
    let state;
    try {
      if (left) { await tail(); state = right; }
      receiver.action?.(left, right);
      tail(state);
    } catch (error) { return [state, error]; }
    return state;
  }`,
  changed: `export function run(receiver, left, right, tail) {
    let state;
    try {
      if (left) state = tail(right);
      else if (right) state = tail(left);
      receiver.action?.(left, right);
      state = tail(state);
      receiver.action?.(left, right);
    } catch (error) { return [state, error]; }
    return state;
  }`,
};

function decompile(name, source, opt) {
  const input = join(work, name + '.js');
  const output = join(work, `${name}-${opt}`);
  const abc = output + '.abc';
  writeFileSync(input, source);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
    `--opt-level=${opt}`, `--output=${abc}`, input]);
  execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
  const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
  const record = records.find(row => row.source_status !== 2);
  assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_printing ?? record?.source_failure)}`);
  return load(readFileSync(join(output, record.source), 'utf8'));
}

async function observeCatch(module, mode, left, right, fail) {
  const trace = [];
  const error = new Error('original failure');
  const mark = (event, value) => {
    trace.push([event, value]);
    if (event === fail) throw error;
  };
  let lookups = 0, calls = 0, tails = 0;
  const receiver = {
    get action() {
      mark(`lookup${++lookups}`);
      if (mode === 'null') return null;
      if (mode === 'undefined') return undefined;
      if (mode === 'not callable') return 5;
      return function (...args) {
        assert.equal(this, receiver);
        mark(`call${++calls}`, args);
      };
    },
  };
  const tail = (...args) => {
    const step = `tail${++tails}`;
    if (!args.length) {
      trace.push([step, undefined]);
      return step === fail ? Promise.reject(error) : Promise.resolve();
    }
    mark(step, args[0]);
    return {step, input: args[0]};
  };
  const result = await module.run(receiver, left, right, tail);
  if (!Array.isArray(result)) return {trace, result};
  assert.ok(result[1] === error || (mode === 'not callable' && result[1] instanceof TypeError));
  return {trace, state: result[0], error: result[1] === error ? 'original' : 'TypeError'};
}

let comparisons = 0;
try {
  for (const [name, body] of Object.entries(fixtures)) {
    const source = `export function run(obj, key, input) { ${body} }\n`;
    const oracle = await load(source);
    for (const opt of name === 'protected' ? [1, 2] : [0, 1, 2]) {
      const recovered = await decompile(name, source, opt);
      for (const mode of ['method', 'null base', 'undefined method', 'null method', 'bad method']) {
        for (const length of [0, 2]) {
          for (const fail of ['', 'key', 'method', 'input', 'iterator getter', 'next', 'done', 'value', 'callee', 'field', 'finish']) {
            assert.deepEqual(observe(recovered, mode, length, fail), observe(oracle, mode, length, fail),
              `${name}/O${opt}, ${mode}, ${length}, ${fail}`);
            ++comparisons;
          }
        }
      }
    }
  }
  console.log(`optional apply arguments: ${comparisons} differential executions`);
  let catchComparisons = 0;
  for (const [name, source] of Object.entries(catchFixtures)) {
    const oracle = await load(source);
    for (const opt of [0, 1, 2]) {
      const recovered = await decompile(`catch-${name}`, source, opt);
      for (const mode of ['method', 'null', 'undefined', 'not callable']) {
        for (const [left, right] of [[1, 2], [0, 2], [0, 0]]) {
          for (const fail of ['', 'lookup1', 'lookup2', 'call1', 'call2', 'tail1', 'tail2']) {
            assert.deepEqual(await observeCatch(recovered, mode, left, right, fail),
              await observeCatch(oracle, mode, left, right, fail), `${name}/O${opt} ${mode} ${fail}`);
            ++catchComparisons;
          }
        }
      }
    }
  }
  console.log(`guarded catch snapshots: ${catchComparisons} differential executions`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
