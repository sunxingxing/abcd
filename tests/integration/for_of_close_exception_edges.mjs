// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-close-exception-edges-'));
const returnLoop = 'for (const v of iterable) { if (check(v)) { result = change(v); return result; } }';
const bodies = {
  'return': returnLoop,
  'nested': `try { ${returnLoop} } catch (e) { log(e); throw e; }`,
  'two-exits': 'for (const v of iterable) { if (check(v)) { result = change(v); return result; } if (check(v)) return result; }',
  'shared-close': 'for (const v of iterable) { const saved = change(v); result = saved; if (check(v)) return; if (check(v + 10)) return; }',
  'conditional': 'for (const v of iterable) { const yes = check(v); if (yes && check(v)) { result = change(v); return result; } }',
  'break': 'for (const v of iterable) { if (check(v)) { result = change(v); break; } } log(result);',
  'throw': 'for (const v of iterable) { if (check(v)) { result = change(v); throw result; } }',
};
const bodyError = new Error('body');
const closeError = new Error('close');
const initialValue = Object.freeze({from: 'before iteration'});

function trace(run, count, selected, failure, outcome) {
  const events = [];
  let index = 0;
  const step = action => {
    events.push(action);
    if (action === failure) throw bodyError;
  };
  const iterable = {[Symbol.iterator]() {
    step('acquire');
    const iterator = {get next() {
      step('get next');
      return function () {
        assert.equal(this, iterator);
        step(`next ${index}`);
        return index < count ? {value: ++index, done: false} : {done: true};
      };
    }};
    if (outcome !== 'missing') Object.defineProperty(iterator, 'return', {get() {
      step('get return');
      if (outcome === 'getter error') throw closeError;
      if (outcome === 'null') return null;
      return function () {
        assert.equal(this, iterator);
        step('call return');
        if (outcome === 'call error') throw closeError;
        return outcome === 'primitive' ? 7 : {};
      };
    }});
    return iterator;
  }};
  const observed = value => value === bodyError ? 'original body error'
    : value === closeError ? 'original close error'
      : value === initialValue ? 'original result object'
        : value instanceof Error ? value.name : value;
  const result = run(iterable, value => { step(`check ${value}`); return value === selected; },
    value => { step(`change ${value}`); return `saved ${value}`; },
    value => events.push(['reported', observed(value)]),
    () => { step('initial'); return initialValue; });
  return {events, result: observed(result)};
}

try {
  for (const [name, body] of Object.entries(bodies)) for (const computed of [false, true]) {
    const fixture = computed ? `${name}-computed` : name;
    const input = join(root, fixture + '.js');
    const code = `export function run(iterable, check, change, log${computed ? ', initial' : ''}) {
      let result = ${computed ? 'initial()' : 'null'};
      try { ${body} } catch (e) { return result; } return result;
    }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    writeFileSync(input, code);
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const label = `${fixture}-${api}-O${level}`;
      const output = join(root, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--value-source', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(record.source_complete, `${label} ${JSON.stringify(record)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      const selections = name === 'shared-close' ? [1, 2, 4, 11, 12] : [1, 2, 4];
      for (const count of [0, 1, 3]) for (const selected of selections)
        for (const failure of [undefined, 'acquire', 'get next', 'next 1', 'check 1', 'change 1', 'change 2'])
          for (const outcome of ['missing', 'null', 'object', 'primitive', 'getter error', 'call error'])
            assert.deepEqual(trace(run, count, selected, failure, outcome),
              trace(original, count, selected, failure, outcome), `${label} ${count} ${selected} ${failure} ${outcome}`);
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
