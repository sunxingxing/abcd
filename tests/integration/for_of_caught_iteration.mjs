import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {copyFileSync, mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, source] = process.argv.slice(2);
const programs = ['swallow', 'branchCatch', 'captured', 'mixed', 'rethrow'];

function trace(fn, values, stepFailure, bodyFailure, closeFailure, stop) {
  const events = [];
  const stepError = new RangeError('step');
  const bodyError = new Error('body');
  const closeError = new TypeError('close');
  const step = name => {
    events.push(name);
    if (stepFailure === name) throw stepError;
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
    events.push(['result', typeof result === 'function' ? result() : result]);
  } catch (error) {
    assert.ok(error === stepError || error === bodyError || error === closeError, String(error));
    events.push(['escaped', error === stepError ? 'step' : error === bodyError ? 'body' : 'close']);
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
  }
  console.log(`${comparisons} O0/O2 caught iteration comparisons`);
} finally {
  rmSync(temporary, {recursive: true, force: true});
}
