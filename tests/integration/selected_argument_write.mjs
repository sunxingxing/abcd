// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, buildDirectory] = process.argv.slice(2);
const root = mkdtempSync(join(buildDirectory, 'selected-argument-write-'));
const marker = new Error('observed effect');
const cases = [
  ['combined', 'upstream && upstream.get(id) || (progress = void 0, make({reset: input.reset, onDirty: input.dirty}))'],
  ['or', 'upstream || (progress = void 0, make(input.reset))'],
  ['and', 'upstream && (progress = void 0, make(input.reset))'],
  ['conditional', 'upstream ? upstream.get(id) : (progress = void 0, make(input.reset))'],
  ['nullish', 'upstream ?? (progress = void 0, make(input.reset))'],
  ['external-write', 'upstream || (input.target.value = input.reset, make(input.dirty))'],
  ['no-write', 'upstream && upstream.get(id) || make(input.reset)'],
];
const moduleOf = text => import('data:text/javascript,' + encodeURIComponent(text));

function observe(create, inputKind, failure) {
  const events = [];
  const effect = (kind, detail) => {
    events.push([kind, detail]);
    if (failure === kind) throw marker;
  };
  const cache = {get set() {
    effect('get set');
    return function (id, value) {
      effect('call set', [this === cache, id, value === upstream ? 'upstream' : value]);
      return id;
    };
  }};
  const replace = () => Object.defineProperty(cache, 'set', {
    configurable: true,
    value() { effect('replaced method'); return 'replaced'; },
  });
  const lookup = {get get() {
    effect('get get');
    replace();
    return function (id) {
      effect('call get', [this === lookup, id]);
      return inputKind === 'found' ? 'kept' : 0;
    };
  }};
  const upstream = inputKind === 'null' ? null : inputKind === 'zero' ? 0 : lookup;
  const input = {
    get reset() { effect('read reset'); replace(); return 'reset'; },
    get dirty() { effect('read dirty'); return 'dirty'; },
    target: new Proxy({}, {set(_, key, value) { effect('write', [key, value]); return true; }}),
  };
  const make = value => {
    effect('make', [value, read()]);
    return 'produced';
  };
  const [run, read] = create(cache, upstream, make, input);
  const data = {get uid() { effect('read uid'); return 'id'; }};
  try {
    return {events, result: run(data), cell: read()};
  } catch (error) {
    assert.equal(error, marker);
    return {events, error: failure, cell: read()};
  }
}

let comparisons = 0;
try {
  for (const [name, argument] of cases) {
    const text = `export function create(cache, upstream, make, input) {
      let progress = 'primed';
      return [data => {
        const id = data.uid;
        return cache.set(id, ${argument});
      }, () => progress];
    }`;
    const original = await moduleOf(text);
    for (const opt of [0, 1, 2]) {
      const stem = `${name}-O${opt}`;
      const source = join(root, stem + '.js');
      const abc = join(root, stem + '.abc');
      const output = join(root, stem);
      writeFileSync(source, text);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, source]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => ['.mjs', '.ets'].some(ext => row.planned_source?.endsWith(`/${stem}${ext}`)));
      assert.ok(record?.source_complete, stem + ' ' + JSON.stringify(record?.source_failure));
      const recovered = await moduleOf(readFileSync(join(output, record.source), 'utf8'));
      for (const value of ['null', 'zero', 'found', 'missing']) {
        for (const failure of [null, 'read uid', 'get set', 'get get', 'call get', 'read reset',
          'read dirty', 'write', 'make', 'call set']) {
          assert.deepEqual(observe(recovered.create, value, failure), observe(original.create, value, failure),
            `${stem} input=${value} failure=${failure}`);
          ++comparisons;
        }
      }
      if (name === 'combined') {
        const eager = await moduleOf(text.replace('const id', 'progress = void 0; const id'));
        const kept = observe(recovered.create, 'found', null);
        assert.equal(kept.cell, 'primed');
        assert.notDeepEqual(kept, observe(eager.create, 'found', null));
        assert.deepEqual(observe(recovered.create, 'missing', null), observe(eager.create, 'missing', null));
      }
    }
  }
  console.log(JSON.stringify({comparisons}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
