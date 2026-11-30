import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {copyFileSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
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

const nestedSource = `export function run(input, visit, mode) {
  let fixed = 0;
  let carried = 0;
  try {
    if (mode) fixed = input.fixed();
    for (const outer of input.items) {
      for (const value of outer) {
        if (value === 0) continue;
        carried = visit(fixed, carried, value);
      }
    }
  } catch (error) {
    return [fixed, carried, error];
  }
  return [fixed, carried];
}`;

function observeNested(run, mode, failure, closeFailure) {
  const events = [];
  const primary = new Error('primary');
  const closing = new Error('closing');
  const event = name => {
    events.push(name);
    if (name === failure) throw primary;
    if (name === closeFailure) throw closing;
  };
  const iterable = (name, values) => ({[Symbol.iterator]() {
    event(`${name}:acquire`);
    let cursor = 0;
    const iterator = {
      get next() {
        event(`${name}:get-next`);
        return function () {
          assert.equal(this, iterator);
          const index = cursor++;
          event(`${name}:next:${index}`);
          return {
            get done() { event(`${name}:done:${index}`); return index >= values.length; },
            get value() { event(`${name}:value:${index}`); return values[index]; },
          };
        };
      },
      get return() {
        event(`${name}:get-return`);
        return function () {
          assert.equal(this, iterator);
          event(`${name}:return`);
          return {};
        };
      },
    };
    return iterator;
  }});
  const outcome = run({
    fixed() { event('fixed'); return 19; },
    get items() { event('get-items'); return iterable('outer', [iterable('a', [0, 2, 3]), iterable('b', [4, 5])]); },
  }, (fixed, carried, value) => {
    event(`visit:${fixed}:${carried}:${value}`);
    return carried + value;
  }, mode);
  if (outcome.length === 2) return {events, outcome};
  const [fixed, carried, thrown] = outcome;
  assert.ok(thrown === primary || thrown === closing, String(thrown));
  return {events, outcome: [fixed, carried, thrown === primary ? 'primary' : 'closing']};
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
  const fieldSource = nestedSource.replace('carried = visit(fixed, carried, value);',
    'const row = { carried: (carried = visit(fixed, carried, value)), fixed }; carried = row.carried;');
  for (const [name, text] of [['nested', nestedSource], ['nested-field', fieldSource]]) {
    const nested = join(temporary, name + '.js');
    writeFileSync(nested, text);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(text));
    assert.deepEqual(observeNested(original, true, 'a:next:2', 'outer:return').outcome, [19, 2, 'primary']);
    for (const level of [0, 2]) {
      const label = `${name}-O${level}`;
      const output = join(temporary, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=12', `--opt-level=${level}`,
        '--output', abc, nested]);
      execFileSync(engine, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label}: ${JSON.stringify(record?.source_failure)}`);
      const {run: actual} = await import(pathToFileURL(join(output, record.source)));
      for (const mode of [false, true]) {
        const fixed = mode ? 19 : 0;
        for (const failure of [undefined, 'fixed', 'get-items', 'outer:next:1', 'outer:done:1', 'outer:value:1',
          'a:acquire', 'a:get-next', 'a:next:2', 'a:done:2', 'a:value:2', 'b:next:1', `visit:${fixed}:2:3`]) {
          for (const closing of [undefined, 'a:get-return', 'a:return', 'outer:get-return', 'outer:return']) {
            assert.deepEqual(observeNested(actual, mode, failure, closing), observeNested(original, mode, failure, closing),
              `${label}/${mode}/${failure}/${closing}`);
            ++comparisons;
          }
        }
      }
    }
  }
  console.log(`${comparisons} O0/O2 caught iteration comparisons`);
} finally {
  rmSync(temporary, {recursive: true, force: true});
}
