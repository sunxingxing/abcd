// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const predicates = {
  and: 'flag && o.right',
  or: 'flag || o.right',
  not: 'flag || !o.right',
  call: 'flag || o.right()',
  reference: 'flag || o.target.right',
  optionalComparison: 'flag && o.target?.count > 0',
  three: 'flag || o.right || o.again',
  nested: 'flag && (o.right || o.again)',
  firstget: 'o.first || o.right',
};

async function execute(run, name, suspends) {
  const results = [];
  const truthy = {[Symbol.toPrimitive]() { throw new Error('ToBoolean must not coerce'); }};
  for (const flag of [undefined, 0, truthy]) {
    for (const right of [false, truthy]) {
      for (const again of [false, true]) {
        for (const fail of [null, 'start', 'then', 'first', 'right', 'invoke', 'again', 'target', 'yes', 'no']) {
          const trace = [];
          const fault = {};
          function observe(name, value) {
            trace.push([name, value]);
            if (name === fail) throw fault;
          }
          const target = {
            get right() { observe('right'); return right; },
            get count() { observe('right'); return right ? 1 : 0; },
          };
          const object = {
            start() {
              assert.equal(this, object);
              observe('start');
              return suspends ? {then(resolve) { observe('then'); resolve(7); }} : 7;
            },
            get first() { observe('first'); return flag; },
            get target() { observe('target'); return target; },
            get right() {
              observe('right');
              if (name !== 'call') return right;
              return function () { assert.equal(this, object); observe('invoke'); return right; };
            },
            get again() { observe('again'); return again; },
            yes(value) { assert.equal(this, object); observe('yes', value); return true; },
            no(value) { assert.equal(this, object); observe('no', value); return false; },
          };
          const value = await run(object, flag);
          if (Array.isArray(value)) {
            assert.equal(value[1], fault);
            results.push({caught: value[0], trace});
          } else results.push({value, trace});
        }
      }
    }
  }
  return results;
}

const scratch = mkdtempSync(join(tmpdir(), 'abcd-decision-local-catch-'));
try {
  let comparisons = 0;
  for (const suspends of [false, true]) {
    for (const [name, condition] of Object.entries(predicates)) {
      const source = `export ${suspends ? 'async ' : ''}function run(o, flag) {
        let v = 0;
        try {
          v = ${suspends ? 'await ' : ''}o.start();
          if (${condition}) return o.yes(v);
          return o.no(v);
        } catch (error) { return [v, error]; }
      }`;
      const label = `${suspends ? 'async' : 'sync'}_${name}`;
      const input = join(scratch, label + '.js');
      const original = join(scratch, label + '.mjs');
      writeFileSync(input, source);
      writeFileSync(original, source);
      const oracle = await execute((await import(pathToFileURL(original))).run, name, suspends);
      for (const level of [0, 1, 2]) {
        const output = join(scratch, `${label}-O${level}`);
        const abc = output + '.abc';
        execFileSync(compiler, ['--module', '--merge-abc', `--opt-level=${level}`,
          '--extension=js', `--record-name=${label}`, `--output=${abc}`, input]);
        execFileSync(structure, [abc, output, '--value-source', '--language-source']);
        const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
        const [record] = records.filter(record => record.source_status !== 2);
        assert.equal(record.source_complete, true, `${label} O${level} ${JSON.stringify(record.source_failure)}`);
        const {run} = await import(pathToFileURL(join(output, record.source)));
        assert.deepEqual(await execute(run, name, suspends), oracle, `${label} O${level}`);
        comparisons += oracle.length;
      }
    }
  }
  console.log(`${comparisons} decision and catch differentials`);
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
