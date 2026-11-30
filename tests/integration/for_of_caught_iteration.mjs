import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {copyFileSync, mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, source] = process.argv.slice(2);
const programs = ['swallow', 'branchCatch', 'captured', 'mixed', 'rethrow'];

function trace(fn, values, stepFailure, bodyFailure, closeFailure, stop, stepOccurrence = 1) {
  const events = [];
  const stepError = new RangeError('step');
  const bodyError = new Error('body');
  const closeError = new TypeError('close');
  const errorKind = error => error === stepError ? 'step' : error === bodyError ? 'body' : 'close';
  let occurrences = 0;
  const step = name => {
    events.push(name);
    if (stepFailure === name && ++occurrences === stepOccurrence) throw stepError;
  };
  const iterable = {[Symbol.iterator]() {
    step('acquire');
    let cursor = 0;
    const iterator = {
      get next() {
        step('next-get');
        return function () {
          assert.equal(this, iterator);
          step('next');
          const index = cursor++;
          return {
            get done() { step('done'); return index >= values.length; },
            get value() { step('value'); return values[index]; },
          };
        };
      },
      get return() {
        events.push('return-get');
        if (closeFailure === 'getter') throw closeError;
        return function () {
          assert.equal(this, iterator);
          events.push('return-call');
          if (closeFailure === 'call') throw closeError;
          return {};
        };
      },
    };
    return iterator;
  }};
  let visits = 0;
  try {
    const result = fn(iterable, value => {
      events.push(['visit', value]);
      if (++visits === bodyFailure) throw bodyError;
    }, stop);
    const returned = typeof result === 'function' ? result() : result;
    if (Array.isArray(returned) && returned.length === 3) {
      const [fixed, carried, error] = returned;
      assert.ok(error === stepError || error === bodyError || error === closeError, String(error));
      events.push(['caught', fixed, carried, errorKind(error)]);
    } else events.push(['result', returned]);
  } catch (error) {
    assert.ok(error === stepError || error === bodyError || error === closeError, String(error));
    events.push(['escaped', errorKind(error)]);
  }
  return events;
}

const temporary = mkdtempSync(join(tmpdir(), 'abcd-for-of-caught-iteration-'));
try {
  const oracle = join(temporary, 'oracle.mjs');
  copyFileSync(source, oracle);
  const expected = await import(pathToFileURL(oracle));
  let comparisons = 0;
  for (const level of [0, 2]) {
    const abc = join(temporary, `O${level}.abc`);
    const output = join(temporary, `O${level}`);
    execFileSync(compiler, ['--module', '--merge-abc', `--opt-level=${level}`, '--output', abc, source]);
    execFileSync(engine, [abc, output, '--value-source']);
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const records = manifest.records.filter(record => record.source_status !== 2);
    assert.equal(records.length, 1);
    assert.equal(records[0].source_complete, true, JSON.stringify(records[0]));
    const actual = await import(pathToFileURL(join(output, records[0].source)));
    for (const name of programs)
      for (const values of [[], [1], [1, 2]])
        for (const stepFailure of [undefined, 'acquire', 'next-get', 'next', 'done', 'value'])
          for (const bodyFailure of [0, 1, 2, 3])
            for (const closeFailure of [undefined, 'getter', 'call'])
              for (const stop of [false, true]) {
                const args = [values, stepFailure, bodyFailure, closeFailure, stop];
                assert.deepEqual(trace(actual[name], ...args), trace(expected[name], ...args),
                  `${name} O${level}, step ${stepFailure}, body ${bodyFailure}, close ${closeFailure}`);
                ++comparisons;
              }
    const invoke = run => (items, event) => run({
      fixed() { event('fixed'); return 19; },
      get items() { event('get items'); return items; },
    }, (carried, value) => {
      event(value);
      return carried + value;
    });
    const current = invoke(actual.mixedSnapshots);
    const original = invoke(expected.mixedSnapshots);
    for (const step of ['next', 'done', 'value'])
      assert.deepEqual(trace(original, [2, 4], step, 0, undefined, false, 2).at(-1),
        ['caught', 19, 2, 'step']);
    for (const values of [[], [2], [2, 4]]) {
      for (const step of [undefined, 'acquire', 'next-get', 'next', 'done', 'value']) {
        for (const occurrence of [1, 2, 3]) for (const body of [0, 1, 2, 3, 4]) {
          const args = [values, step, body, undefined, false, occurrence];
          assert.deepEqual(trace(current, ...args), trace(original, ...args),
            `mixed snapshots O${level}: ${values}/${step}/${occurrence}/${body}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} O0/O2 caught iteration comparisons`);
} finally {
  rmSync(temporary, {recursive: true, force: true});
}
