// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const scratch = mkdtempSync(join(process.cwd(), 'abcd-array-captured-rest-'));
const fixtures = {
  late: `const [first, second, ...rest] = values;
    capture(() => first, () => second);
    return rest;`,
  early: `capture(() => first);
    const [first, second, ...rest] = values;
    capture(() => second);
    return rest;`,
  lateRest: `const [, ...rest] = values; capture(() => rest); return rest;`,
  usedHeadRest: `const [head, ...rest] = values; capture(() => rest); return [head, rest];`,
  earlyRest: `capture(() => rest); const [, ...rest] = values; return rest;`,
  onlyRest: `const [...rest] = values; capture(() => rest); return rest;`,
  caughtRest: `try { const [, ...rest] = values; capture(() => rest); return rest; }
    catch (error) { return error; }`,
};
const abrupt = new Error('iterator or setter failed');

function collect(values, capture) {
  let first, second, seen = 0, index = 0;
  const rest = [];
  for (const value of values) {
    if (seen === 0) { first = value; ++seen; }
    else if (seen === 1) { second = value; ++seen; }
    else rest[index++] = value;
  }
  capture(() => first, () => second);
  return rest;
}

function tail(values, skip) {
  const rest = [];
  let index = 0, head;
  for (const value of values) {
    if (skip) { head = value; skip = false; continue; }
    rest[index++] = value;
  }
  return {head, rest};
}

function collectLexicalRest(name, values, capture) {
  if (name === 'earlyRest') capture(() => rest);
  let value;
  try {
    value = tail(values, name !== 'onlyRest');
  } catch (error) {
    if (name === 'caughtRest') return error;
    throw error;
  }
  const {head, rest} = value;
  if (name !== 'earlyRest') capture(() => rest);
  return name === 'usedHeadRest' ? [head, rest] : rest;
}

function observe(run, length, fail, at, setter) {
  let trace = '';
  let readers, rest, error;
  const values = {
    [Symbol.iterator]() {
      trace += 'iterator;';
      let index = 0;
      return {
        get next() {
          trace += 'next getter;';
          return function() {
            const step = index++;
            trace += `next ${step};`;
            if (readers) {
              assert.throws(readers[0], ReferenceError);
              trace += 'binding uninitialized;';
            }
            if (step === at && fail === 'next') throw abrupt;
            return {
              get done() {
                trace += `done ${step};`;
                if (step === at && fail === 'done') throw abrupt;
                return step >= length;
              },
              get value() {
                trace += `value ${step};`;
                if (step === at && fail === 'value') throw abrupt;
                return step === 1 ? undefined : step + 10;
              },
            };
          };
        },
        get return() {
          trace += 'return getter;';
          return () => { trace += 'return call;'; return {}; };
        },
      };
    },
  };
  if (setter) Object.defineProperty(Array.prototype, '0', {
    configurable: true,
    set(value) {
      trace += `set ${value};`;
      if (setter === 'throw') throw abrupt;
    },
  });
  try {
    rest = run(values, (...captures) => { trace += 'capture;'; readers = captures; });
  } catch (cause) {
    error = cause;
  } finally {
    if (setter) delete Array.prototype[0];
  }
  const captured = readers?.map(read => {
    try { return read(); } catch (cause) { return cause.name; }
  });
  const sharesResult = captured?.some(value => Array.isArray(value) &&
    (value === rest || (Array.isArray(rest) && rest.includes(value))));
  return {trace, error, captured, rest, sharesResult};
}

try {
  let comparisons = 0;
  for (const [name, body] of Object.entries(fixtures)) {
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, `export function run(values, capture) { ${body} }\n`);
    const capturesRest = name.endsWith('Rest');
    const expected = capturesRest ? collectLexicalRest.bind(null, name) : collect;
    for (const level of capturesRest ? [0, 1, 2] : [1, 2]) {
      const output = join(scratch, `${name}-O${level}`);
      execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [`${output}.abc`, output, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(row => row.source_status !== 2);
      if (name === 'early') {
        assert.equal(record.source_status, 3, 'a closure created before acquisition can observe the prefix during rest');
        assert.deepEqual(record.source_causes.at(-1), {domain: 'abcd::source::TreePrintError', value: 0});
        continue;
      }
      assert.equal(record.source_complete, true, JSON.stringify(record));
      const recovered = await import(pathToFileURL(join(output, record.source)).href);
      for (const length of [0, 1, 2, 4]) for (const fail of [undefined, 'next', 'done', 'value'])
        for (const at of [0, 1, 2]) for (const setter of [undefined, 'ignore', 'throw']) {
          const args = [length, fail, at, setter];
          assert.deepEqual(observe(recovered.run, ...args), observe(expected, ...args),
            `${name}-O${level}: ${JSON.stringify(args)}`);
          ++comparisons;
        }
    }
  }
  console.log(`${comparisons} captured array rest behavior comparisons`);
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
