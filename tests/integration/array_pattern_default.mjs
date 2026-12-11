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
  boolean: 'const [a, b = false] = input; return consume(a, b);',
  rest: 'const [a = "head", ...rest] = input; return consume(a, rest);',
  plain: 'const [a, b] = input; return consume(a, b);',
  effectful: 'const [a, b = fallback()] = input; return consume(a, b);',
};

const load = async source => (await import('data:text/javascript,' + encodeURIComponent(source))).run;
function observe(run, values, fault) {
  const error = {};
  const trace = [];
  function event(label) {
    trace.push(label);
    if (label === fault) throw error;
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
  function fallback() { event('fallback'); return 'computed'; }
  try {
    return {trace, result: run(input, consume, fallback)};
  } catch (caught) {
    if (caught?.name === 'AssertionError') throw caught;
    return {trace, thrown: caught === error ? 'original' : caught?.name};
  }
}

let comparisons = 0;
try {
  for (const [name, body] of Object.entries(fixtures)) {
    const source = `export function run(input, consume, fallback) { ${body} }`;
    const original = await load(source);
    const file = join(work, name + '.js');
    writeFileSync(file, source);
    for (const opt of [0, 2]) {
      const output = join(work, `${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=17',
        `--record-name=${name}`, `--opt-level=${opt}`, `--output=${abc}`, file]);
      execFileSync(engine, [abc, output, '--value-source', '--language-source', '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_complete || row.source_failure);
      assert.ok(record, JSON.stringify(records));
      if (name === 'effectful' && !record.source_complete) {
        assert.ok(record.source_failure.causes.some(cause => cause.domain === 'abcd::source::CloseEntryError'),
          JSON.stringify(record));
        continue;
      }
      assert.ok(record.source_complete, JSON.stringify(record));
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const values of [[], [undefined], [1], [undefined, undefined], [null, false], [0, ''], [1, 2, 3]]) {
        for (const fault of ['', 'get next', 'next 1', 'done 1', 'value 0', 'value 1',
          'get return', 'return', 'primitive step', 'primitive close', 'fallback']) {
          assert.deepEqual(observe(recovered, values, fault), observe(original, values, fault),
            JSON.stringify({name, opt, values, fault}));
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} array pattern behavior comparisons`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
