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

let comparisons = 0;
try {
  for (const [name, body] of Object.entries(fixtures)) {
    const source = `export function run(obj, key, input) { ${body} }\n`;
    const oracle = await load(source);
    const input = join(work, name + '.js');
    writeFileSync(input, source);
    for (const opt of name === 'protected' ? [2] : [0, 2]) {
      const output = join(work, `${name}-${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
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
} finally {
  rmSync(work, {recursive: true, force: true});
}
