// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {copyFileSync, mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler, fixture] = process.argv.slice(2);
const cases = ['oneArm', 'twoArms', 'chained', 'mixedSelection', 'inLoop', 'loopCarried',
  'inClosure', 'acrossAwait', 'inFinally', 'namedStore', 'computedStore'];
const steps = ['initial', 'first', 'test', 'yes', 'no', 'save', 'middle', 'second',
  'extra', 'last', 'shared', 'fallback', 'items', 'next', 'close', 'cleanup'];

async function evaluate(module) {
  const results = [];
  for (const name of cases) {
    for (let flags = 0; flags < 32; ++flags) {
      const bit = n => Boolean(flags & (1 << n));
      const canStore = name === 'namedStore' || name === 'computedStore';
      const failures = canStore ? [...steps, 'target', 'key', 'coerce', 'set', 'read'] : steps;
      const iterationFailures = name === 'loopCarried' ? ['next second', 'done second', 'value second'] : [];
      for (const failure of [undefined, ...failures, ...iterationFailures]) {
        const trace = [];
        const raised = new Error('sentinel');
        const initial = {};
        const saved = {};
        const truthy = {[Symbol.toPrimitive]() { throw new Error('coerced truthy object'); }};
        const input = {
          caught(error, value) {
            assert.equal(this, input);
            assert.equal(error, raised);
            trace.push(['caught', value === initial ? 'initial' : value === saved ? 'saved' : value]);
            return -1;
          },
        };
        if (canStore) {
          const effect = (step, argument) => {
            trace.push([step, argument === saved ? 'saved' : argument]);
            if (failure === step) throw raised;
          };
          const target = {
            set value(value) { assert.equal(this, target); effect('set', value); },
            get value() { assert.equal(this, target); effect('read'); return bit(1); },
          };
          Object.defineProperty(input, 'target', {get() {
            assert.equal(this, input); effect('target'); return target;
          }});
          input.key = function () {
            assert.equal(this, input); effect('key');
            return {[Symbol.toPrimitive]() { effect('coerce'); return 'value'; }};
          };
        }
        let count = 0;
        const items = {
          [Symbol.iterator]() { return this; },
          next() {
            trace.push(['next']);
            if (failure === 'next' || (failure === 'next second' && count === 1)) throw raised;
            const index = count++;
            if (name !== 'loopCarried' || index !== 1) return index < 2 ? {value: count, done: false} : {done: true};
            return {
              get done() {
                trace.push(['done second']);
                if (failure === 'done second') throw raised;
                return false;
              },
              get value() {
                trace.push(['value second']);
                if (failure === 'value second') throw raised;
                return 2;
              },
            };
          },
          return() {
            trace.push(['close']);
            if (failure === 'close') throw raised;
            return {};
          },
        };
        const values = {initial, first: bit(0) ? truthy : false, test: bit(1),
          yes: 31, no: 37, save: saved, middle: bit(2), second: bit(3),
          extra: 41, last: bit(4), shared: 1, fallback: 0, items, cleanup: undefined};
        for (const [key, result] of Object.entries(values)) {
          input[key] = function (value) {
            assert.equal(this, input);
            trace.push([key, value === initial ? 'initial' : value === saved ? 'saved' : value]);
            if (failure === key) throw raised;
            return result;
          };
        }
        let outcome;
        try {
          const result = module[name](input);
          outcome = typeof result === 'function' ? result() : await result;
        } catch (error) {
          assert.equal(error, raised);
          outcome = 'escaped';
        }
        results.push({name, flags, failure, trace, outcome});
      }
    }
  }
  return results;
}

function run(command, args) {
  const result = spawnSync(command, args, {encoding: 'utf8', timeout: 30000});
  assert.equal(result.status, 0, result.error?.message ?? result.stderr);
}

const temporary = mkdtempSync(join(tmpdir(), 'abcd-phased-decision-statements-'));
try {
  const oracle = join(temporary, 'oracle.mjs');
  copyFileSync(fixture, oracle);
  const expected = (await evaluate(await import(pathToFileURL(oracle)))).map(row => {
    // This SDK protects the normal-return cleanup call with the finally
    // handler in both optimizations. A cleanup throw therefore enters the
    // exceptional cleanup once more in ABC; the JS source calls it once.
    if (row.name !== 'inFinally' || row.failure !== 'cleanup') return row;
    return {...row, trace: [...row.trace, ['cleanup', undefined]]};
  });
  let comparisons = 0;
  for (const level of [0, 1, 2]) {
    const abc = join(temporary, `O${level}.abc`);
    const output = join(temporary, `O${level}`);
    run(compiler, ['--module', '--merge-abc', `--opt-level=${level}`, '--output', abc, fixture]);
    run(structure, [abc, output, '--value-source']);
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const records = manifest.records.filter(record => record.source_status !== 2);
    assert.equal(records.length, 1);
    assert.equal(records[0].source_complete, true, JSON.stringify(records[0]));
    const candidate = await import(pathToFileURL(join(output, records[0].source)));
    const actual = await evaluate(candidate);
    assert.equal(actual.length, expected.length);
    for (const [index, row] of actual.entries()) {
      assert.deepEqual(row, expected[index], `O${level} ${row.name}, flags ${row.flags}, failure ${row.failure}`);
    }
    comparisons += expected.length;
  }
  console.log(`${comparisons} O0/O2 statement decision comparisons`);
} finally {
  rmSync(temporary, {recursive: true, force: true});
}
