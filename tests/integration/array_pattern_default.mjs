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
  gap: 'const [a = 7, b, c = 7, d] = input; return consume(a, b, c, d);',
  fraction: 'const [a = 2.5, b = 2.5] = input; return consume(a, b);',
  text: 'const [a = "word", b = "word"] = input; return consume(a, b);',
  boolean: 'const [a, b = false] = input; return consume(a, b);',
  rest: 'const [a = "head", ...rest] = input; return consume(a, rest);',
  plain: 'const [a, b] = input; return consume(a, b);',
  effectful: 'const [a, b = fallback()] = input; return consume(a, b);',
  computed: 'const [a = 7, b = fallback()] = input; return consume(a, b);',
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
    for (const api of [17, 24]) for (const opt of [0, 2]) {
      const output = join(work, `${name}-API${api}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=' + api,
        `--record-name=${name}`, `--opt-level=${opt}`, `--output=${abc}`, file]);
      execFileSync(engine, [abc, output, '--value-source', '--language-source', '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_complete || row.source_failure);
      assert.ok(record, JSON.stringify(records));
      if ((name === 'effectful' || name === 'computed') && !record.source_complete) {
        assert.ok(record.source_failure.causes.some(cause => cause.domain === 'abcd::source::CloseEntryError'),
          JSON.stringify(record));
        continue;
      }
      assert.ok(record.source_complete, JSON.stringify(record));
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const values of [[], [undefined], [1], [undefined, undefined], [null, false], [0, ''], [1, 2, 3],
        [undefined, 2, undefined, 4], [1, undefined, 3, undefined], [null, 0, false, '']]) {
        for (const fault of ['', 'get next', 'next 1', 'done 1', 'value 0', 'value 1',
          'value 2', 'done 3', 'value 3', 'get return', 'return', 'primitive step', 'primitive close', 'fallback']) {
          assert.deepEqual(observe(recovered, values, fault), observe(original, values, fault),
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
