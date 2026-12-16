// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, buildDirectory] = process.argv.slice(2);
const root = mkdtempSync(join(buildDirectory, 'argument-snapshot-owner-'));
const marker = new Error('observed effect');
const cases = [
  ['direct', 'return table.set(key, source.count++);'],
  ['conditional', 'const old = table.get(key); if (old === null) table.set(key, source.count++); return old;'],
  ['named', 'return table.set(key, ++source.count);'],
  ['computed', 'return table.set(key, source[slot]++);'],
  ['after', 'const result = table.set(key, source.count++); return [result, source.count];'],
  ['later-effect', 'return table.set(key, source.count++, source.after());'],
  ['earlier-effect', 'return table.set(source.before(), source.count++);'],
  ['isolated', 'const old = source.count++; return table.set(key, old);'],
];
const moduleOf = text => import('data:text/javascript,' + encodeURIComponent(text));

function observe(run, initial, failure) {
  const events = [];
  const effect = (kind, detail) => {
    events.push([kind, detail]);
    if (failure === kind) throw marker;
  };
  const cell = initial === 'convert' ? {[Symbol.toPrimitive](hint) {
    effect('numeric', hint);
    return 3;
  }} : initial === 'symbol' ? Symbol('not numeric') : initial;
  const fields = {count: cell, other: -9};
  let keys = 0;
  const slot = {[Symbol.toPrimitive](hint) { effect('key', hint); return keys++ ? 'other' : 'count'; }};
  const table = {
    get(id) { effect('get old', [this === table, id]); return null; },
    get set() {
      effect('get callee');
      return function (id, value, tail) {
        effect('call', [this === table, id, value, tail]);
        return value;
      };
    },
  };
  const state = new Proxy({
    before() { effect('before'); return 'earlier'; },
    after() { effect('after'); return 'later'; },
  }, {
    get(target, key) {
      if (!(key in fields)) return target[key];
      effect('read', key);
      Object.defineProperty(table, 'set', {
        configurable: true,
        value() { effect('replaced callee'); return 'replaced'; },
      });
      return fields[key];
    },
    set(_, key, value) {
      effect('write', [key, value]);
      if (failure === 'refused write') return false;
      fields[key] = value;
      return true;
    },
  });
  let result;
  try { result = run(table, state, 'id', slot); }
  catch (error) {
    if (error !== marker) assert.ok(error instanceof TypeError);
    result = error === marker ? 'effect exception' : 'TypeError';
  }
  return {events, result, keys, count: fields.count === cell ? 'unchanged' : fields.count, other: fields.other};
}

let comparisons = 0;
try {
  for (const [name, body] of cases) {
    const text = `export function run(table, source, key, slot) { ${body} }`;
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
      for (const value of [0, -0, 2, 4n, '5', 'convert', 'symbol']) {
        for (const failure of [null, 'get old', 'get callee', 'before', 'key', 'numeric', 'read',
          'write', 'refused write', 'after', 'call']) {
          assert.deepEqual(observe(recovered.run, value, failure), observe(original.run, value, failure),
            `${stem} value=${value} failure=${failure}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(JSON.stringify({comparisons}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
