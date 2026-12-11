// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-initialized-cell-reference-'));
const body = `try {
    return data?.head.combine(data?.head.get('a') + tail, data?.head.get('b'));
  } catch (error) {
    return note(error);
  }`;
const binding = `let data = value;
  keep(() => data);`;
const variants = {
  local: `${binding}\n  ${body}`,
  incoming: `${binding}\n  return () => { ${body} };`,
  tdz: `function update() { ${body} }
  if (early) return update();
  let data = value;
  return update();`,
};

function observe(run, incoming, absent, failAt) {
  const events = [];
  const fault = new Error('sentinel');
  const step = (name, value) => {
    events.push(name);
    if (name === failAt) throw fault;
    return value;
  };
  const head = {
    get combine() {
      return step('combine-get', function (a, b) {
        assert.equal(this, head);
        return step('combine-call', [a, b]);
      });
    },
    get get() {
      Object.defineProperty(head, 'combine', {configurable: true,
        value() { throw new Error('used the replacement combine'); }});
      return step('get-method', function (key) {
        assert.equal(this, head);
        return step(`get-${key}`, key);
      });
    },
  };
  const value = absent ? null : {get head() { return step('head', head); }};
  const tail = {[Symbol.toPrimitive]() { return step('tail', ' suffix'); }};
  let read;
  const note = error => {
    assert.equal(error, fault);
    events.push('catch');
    return 'caught';
  };
  let result = run(value, tail, null, callback => { read = callback; }, note, false);
  if (incoming) result = result();
  assert.equal(read(), value);
  return {result, events};
}

async function checkSequentialSelections() {
  const render = `points.forEach((point, i) => {
    if (!api.invalid(feature.featureName, point.value)) {
      out.push({
        value: api.convert(point.value, bounds),
        round: !multi ? (!day || !(day.length > 0)
          ? (api.isAbnormal(point.value, feature.featureName,
              feature?.dotLine?.lower?.[i], feature?.dotLine?.upper?.[i], label) ? 1 : 0)
          : api.byDay(i, day)) : api.multi(point.value),
      });
    } else { out.push({value: -1, round: 0}); }
  })`;
  const variants = {
    stored: `const label = state.label; const bounds = state.range; return ${render};`,
    deferred: `const bounds = state.range; const render = () => ${render};
      if (early) render();
      const label = state.label;
      return render();`,
  };
  const trace = (run, {early, multi, day, invalid, missing}, failAt = 0) => {
    const events = [];
    const fault = new Error('sentinel');
    const step = (name, value) => {
      events.push(name);
      if (events.length === failAt) throw fault;
      return value;
    };
    const out = {get push() {
      return step('push-get', function (value) {
        assert.equal(this, out);
        step('push ' + JSON.stringify(value));
      });
    }};
    const chart = {
      get lower() { return step('lower', {get 0() { return step('lower-index', 1); }}); },
      get upper() { return step('upper', {get 0() { return step('upper-index', 4); }}); },
    };
    const feature = {
      get featureName() { return step('name', 'sample'); },
      get dotLine() { return step('chart', missing ? null : chart); },
    };
    const state = {
      get feature() { return step('feature', feature); },
      get label() { return step('label', 'label'); },
      get range() { return step('range', 100); },
    };
    const point = {get value() { return step('value', 2); }};
    const api = {
      invalid() { return step('invalid', invalid); },
      convert(value, range) {
        assert.equal(this, api);
        Object.defineProperty(out, 'push', {value() { throw new Error('replacement push'); }});
        return step('convert', value / range);
      },
      isAbnormal(value, name, lower, upper, label) {
        assert.equal(this, api);
        assert.equal(label, 'label');
        return step('abnormal', value >= lower && value <= upper);
      },
      byDay() { return step('day', 7); },
      multi() { return step('multi', 9); },
    };
    try {
      run(out, state, [point], day ? [1] : undefined, api, multi, early);
      return {events};
    } catch (error) {
      if (error === fault) return {events, error: 'sentinel'};
      if (error instanceof ReferenceError) return {events, error: 'TDZ'};
      throw error;
    }
  };
  let comparisons = 0;
  for (const [name, variant] of Object.entries(variants)) {
    const input = join(root, `nested-${name}.mjs`);
    writeFileSync(input, `export function run(out, state, points, day, api, multi, early) {
      const feature = state.feature; ${variant}
    }`);
    const {run: original} = await import(pathToFileURL(input));
    for (const opt of [0, 2]) {
      const out = join(root, `nested-${name}-O${opt}`);
      const abc = `${out}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_status, 0, `${name} O${opt}: ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(out, record.source)));
      for (const scenario of [
        {}, {missing: true}, {day: true}, {multi: true}, {invalid: true}, {early: name === 'deferred'},
      ]) {
        const originalTrace = trace(original, scenario);
        if (scenario.early) {
          assert.equal(originalTrace.error, 'TDZ');
          assert.equal(originalTrace.events.at(-1), 'upper-index');
        }
        for (let failAt = 0; failAt <= originalTrace.events.length; ++failAt) {
          assert.deepEqual(trace(run, scenario, failAt), trace(original, scenario, failAt),
            `${name} O${opt} ${JSON.stringify(scenario)} at event ${failAt}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} nested lexical guard behavior comparisons`);
}

try {
  for (const [name, contents] of Object.entries(variants)) {
    const input = join(root, `${name}.mjs`);
    writeFileSync(input, `export function run(value, tail, sink, keep, note, early) {\n  ${contents}\n}\n`);
    const {run: original} = await import(pathToFileURL(input));
    if (name === 'tdz') {
      const failure = original(null, '', null, null, error => error, true);
      assert.ok(failure instanceof ReferenceError);
    }
    for (const opt of [0, 2]) {
      const out = join(root, `${name}-O${opt}`);
      const abc = `${out}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=14',
        `--opt-level=${opt}`, `--record-name=${name}`, `--source-file=${name}.js`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      if (name === 'tdz' && !record?.source_complete) {
        const route = record?.source_failure?.call_reference;
        assert.equal(record?.source_status, 3, JSON.stringify(record));
        assert.ok(Number.isInteger(route?.checked?.guard_pc), JSON.stringify(record));
        continue;
      }
      assert.equal(record?.source_status, 0, `${name} O${opt} ${JSON.stringify(record)}`);
      const {run} = await import(pathToFileURL(join(out, record.source)));
      if (name === 'tdz') {
        const failure = run(null, '', null, null, error => error, true);
        assert.ok(failure instanceof ReferenceError);
        continue;
      }
      for (const absent of [false, true]) for (const failure of [null, 'head', 'combine-get',
        'get-method', 'get-a', 'tail', 'get-b', 'combine-call']) {
        assert.deepEqual(observe(run, name === 'incoming', absent, failure),
          observe(original, name === 'incoming', absent, failure), `${name} O${opt}, fault=${failure}`);
      }
    }
  }
  await checkSequentialSelections();
} finally {
  rmSync(root, {recursive: true, force: true});
}
