// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const start = `if (input.rows) {
  const rows = input.rows;
  if (rows && rows.length > threshold) {`;
const initialLoop = `for (const row of rows) if (row) visit(result, row);`;
const nextLoop = `if (input.inner) { for (const row of result) if (row) visit(rows, row); }`;
const end = `if (input.ready) return result;
  }
}`;
const body = `${start} const result = init(); ${initialLoop} ${nextLoop} ${end}`;
const variants = {
  twoLoops: body,
  construct: body.replace('init()', 'new init()'),
  breakFirst: body.replace('if (row) visit(result, row);', 'if (row && visit(result, row)) break;'),
  ordinaryLoop: body.replace(nextLoop,
    'if (input.inner) { for (let i = 0; i < result.length; ++i) visit(rows, result[i]); }'),
  caught: `try { ${body} } catch (error) { return error; }`,
};

function observe(run, mode, failure) {
  const trace = [];
  const sentinel = new Error('original exception');
  const closeFailure = new Error('close exception');
  const note = event => {
    trace.push(event);
    if (failure === event || (failure === 'body and close' &&
        (event === 'visit rows 1' || event === 'close rows'))) {
      throw event === 'close rows' ? closeFailure : sentinel;
    }
  };
  function iterable(name, items) {
    return {
      length: items.length,
      0: items[0],
      1: items[1],
      [Symbol.iterator]() {
        note(`acquire ${name}`);
        let step = 0;
        const iterator = {
          get next() {
            note(`next getter ${name}`);
            return function () {
              assert.equal(this, iterator);
              note(`next ${name}`);
              return step < items.length ? {value: items[step++], done: false} : {done: true};
            };
          },
          return() {
            assert.equal(this, iterator);
            note(`close ${name}`);
            return {};
          },
        };
        return iterator;
      },
    };
  }
  const rows = iterable('rows', mode === 'empty' ? [] : [1, 2]);
  const result = iterable('result', [3, 4]);
  let reads = 0;
  const input = {
    get rows() {
      note(`rows ${++reads}`);
      if (mode === 'missing' || (mode === 'vanishes' && reads === 2)) return null;
      return rows;
    },
    get inner() { note('inner'); return mode !== 'skip inner'; },
    get ready() { note('ready'); return mode !== 'skip return'; },
  };
  const threshold = {[Symbol.toPrimitive]() { note('coerce'); return 0; }};
  function init() { note('init'); return result; }
  function visit(target, value) {
    assert.ok(target === result || target === rows);
    note(`visit ${target === result ? 'rows' : 'result'} ${value}`);
    return mode === 'break';
  }
  try {
    const value = run(input, threshold, init, visit);
    assert.ok(value === undefined || value === result || value === sentinel || value === closeFailure);
    return {trace, result: value === result ? 'result' : value?.message ?? 'undefined'};
  } catch (error) {
    assert.ok(error === sentinel || error === closeFailure);
    return {trace, thrown: error.message};
  }
}

const scratch = mkdtempSync(join(tmpdir(), 'abcd-decision-native-iteration-'));
let compared = 0;
try {
  const source = Object.entries(variants).map(([name, body]) =>
    `export function ${name}(input, threshold, init, visit) { ${body} }`).join('\n');
  const input = join(scratch, 'decision_iteration.js');
  writeFileSync(input, source);
  const expected = await import('data:text/javascript,' + encodeURIComponent(source));
  for (const level of [0, 1, 2]) {
    const out = join(scratch, `O${level}`);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${out}.abc`, input]);
    execFileSync(engine, [`${out}.abc`, out, '--value-source']);
    const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
    const [record] = manifest.records.filter(row => row.source_status !== 2);
    assert.equal(record.source_complete, true, `O${level}: ${JSON.stringify(record.source_failure)}`);
    const actual = await import(pathToFileURL(join(out, record.source)));
    for (const name of Object.keys(variants)) {
      for (const mode of ['full', 'missing', 'vanishes', 'empty', 'skip inner', 'skip return', 'break']) {
        for (const failure of [undefined, 'rows 1', 'rows 2', 'coerce', 'init', 'acquire rows', 'next getter rows',
          'next rows', 'visit rows 1', 'close rows', 'inner', 'acquire result', 'next getter result',
          'next result', 'visit result 3', 'ready', 'body and close']) {
          assert.deepEqual(observe(actual[name], mode, failure), observe(expected[name], mode, failure),
            `${name}/O${level} ${mode}, ${failure}`);
          compared++;
        }
      }
    }
  }
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
console.log(`${compared} O0/O2 native iteration comparisons in staged decisions`);
