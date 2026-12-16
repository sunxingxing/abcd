// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-staged-numeric-updates-'));

async function observe(run, name, size, fault, catchFault) {
  const events = [];
  const error = new Error(fault);
  const catchError = new Error('catch');
  const values = {
    *[Symbol.iterator]() {
      try {
        for (let index = 0; index < size; index++) {
          events.push(['step', index]);
          yield index;
        }
      } finally {
        events.push(['close']);
      }
    },
  };
  const input = {
    prepare(item) {
      assert.equal(this, input);
      events.push(['prepare', item]);
      if (name === 'inner') return fault === `prepare:${item}` ? Promise.reject(error) : Promise.resolve();
      if (fault === `prepare:${item}`) throw error;
    },
    check(item) {
      assert.equal(this, input);
      events.push(['check', item]);
      if (fault === `check:${item}`) throw error;
    },
    caught(thrown, failures) {
      assert.equal(this, input);
      assert.equal(thrown, error);
      events.push(['caught', failures]);
      if (catchFault) throw catchError;
    },
  };
  try {
    const awaited = name === 'inner' ? values : fault === 'await' ? Promise.reject(error) : Promise.resolve(values);
    return {value: await run(awaited, input), events};
  } catch (thrown) {
    assert.ok(thrown === error || thrown === catchError);
    return {thrown: thrown === error ? fault : 'catch', events};
  }
}

try {
  let comparisons = 0;
  for (const name of ['outer', 'inner', 'dec']) {
    const source = `export async function run(values, input) {
      let x = 0, y = 0;
      ${name === 'inner' ? '' : 'const items = await values;'}
      for (const item of ${name === 'inner' ? 'values' : 'items'}) {
        try {
          ${name === 'inner' ? 'await ' : ''}input.prepare(item);
          ${name === 'dec' ? '--x' : 'x++'};
          input.check(item);
        } catch (error) {
          y++;
          input.caught(error, y);
        }
      }
      return [x, y];
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    for (const api of [12, 24]) for (const level of [0, 1, 2]) {
      const label = `${name}-API${api}-O${level}`;
      const output = join(directory, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const size of [0, 1, 3]) for (const catchFault of [false, true]) {
        for (const fault of ['', 'await', 'prepare:0', 'check:0', 'prepare:1', 'check:1']) {
          assert.deepEqual(await observe(recovered, name, size, fault, catchFault),
            await observe(original, name, size, fault, catchFault), `${label} ${size} ${fault} ${catchFault}`);
          comparisons++;
        }
      }
    }
  }
  // A completed sibling finally cannot resume after a later postfix write.
  // Nested finalizers must still run for normal completion and exceptions.
  for (const [name, op, wait] of [['siblings', '++', ''], ['nested', '--', 'await ']]) {
    const source = `export async function run(n, f) {
      let x = 0;
      try { f("start"); } finally { f("first"); }
      while (n-- > 0) {
        f(x${op});
        try {
          ${wait ? 'try {' : ''}
          ${wait}f("body");
          ${wait ? '} finally { f("inner"); }' : ''}
        } finally { f("last"); }
        f(x);
      }
      return x;
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    const trace = async (run, size, fault) => {
      const events = [];
      const error = {};
      try {
        const result = await run(size, value => {
          events.push(value);
          if (value === fault) throw error;
        });
        return [result, events];
      } catch (caught) {
        assert.equal(caught, error);
        return ['throw', events];
      }
    };
    for (const level of [0, 1, 2]) {
      const output = join(directory, name + level);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, name + JSON.stringify(row?.source_failure));
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const size of [0, 2]) for (const fault of [null, 'start', 'first', 0, 'body', 'inner', 'last']) {
        assert.deepEqual(await trace(recovered, size, fault), await trace(original, size, fault));
        comparisons++;
      }
    }
  }
  const spreads = {
    direct: 'const result = fn(...args, 13); return [result, ++index];',
    member: 'const result = owner.call(...args, 13); return [result, index++, index];',
    caught: 'try { const result = fn(...args, 13); return [result, ++index]; } catch (error) { return error; }',
    array: 'const result = fn([...args, 13]); return [result, --index];',
  };
  const spreadTrace = (run, name, size, fault, start) => {
    const events = [];
    const failure = {};
    const step = event => {
      events.push(event);
      if (event === fault) throw failure;
    };
    const args = { *[Symbol.iterator]() {
      step('iterator');
      for (let i = 0; i < size; ++i) { step(i); yield i; }
    } };
    const call = function(...values) {
      assert.equal(this, name === 'member' ? owner : undefined);
      step('call');
      return values;
    };
    const owner = {get call() { step('get'); return call; }};
    const index = {[Symbol.toPrimitive]() { step('convert'); return start; }};
    try {
      const value = run(call, owner, args, index);
      return {events, value: value === failure ? 'caught' : value};
    } catch (error) {
      assert.equal(error, failure);
      return {events, value: 'thrown'};
    }
  };

  let spreadComparisons = 0;
  for (const [name, body] of Object.entries(spreads)) {
    const source = `export function run(fn, owner, args, index) { ${body} }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(directory, `spread-${name}.js`);
    writeFileSync(input, source);
    for (const api of [12, 24]) for (const level of [0, 1, 2]) {
      const label = `spread-${name}-API${api}-O${level}`;
      const output = join(directory, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const size of [0, 1, 3]) for (const fault of ['', 'get', 'iterator', 0, 'call', 'convert'])
        for (const start of [5, 5n]) {
          assert.deepEqual(spreadTrace(recovered, name, size, fault, start),
            spreadTrace(original, name, size, fault, start), `${label} ${size} ${fault} ${start}`);
          ++spreadComparisons;
        }
    }
  }
  console.log(`Staged numeric updates: ${comparisons} behavior comparisons and ${spreadComparisons} spread comparisons passed`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
