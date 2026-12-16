// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, buildDirectory] = process.argv.slice(2);
const root = mkdtempSync(join(buildDirectory, 'retained-literal-snapshot-'));
const prefix = '"__\\0is_clz"';
const cases = [
  ['postfix', `const key = [${prefix}, index++].join('_'); box[key] = true; return index;`],
  ['escape', `const values = [${prefix}, index++]; box.save(values); return index;`],
  ['another-operand', `const key = [${prefix}, index++, box.next()].join('_'); box[key] = true; return index;`],
  ['prefix', `const key = [${prefix}, ++index].join('_'); box[key] = true; return index;`],
  ['caught', `try { const key = [${prefix}, index++].join('_'); box[key] = true; }
    catch(e) { box.caught(e); } return index;`],
];
const marker = new Error('original effect');
const moduleOf = source => import('data:text/javascript,' + encodeURIComponent(source));

function observe(create, kind, throwsAt) {
  const events = [];
  const saved = [];
  const effect = (label, value) => {
    events.push([label, value]);
    if (label === throwsAt) throw marker;
    return value;
  };
  let initial = kind;
  if (kind === 'convert') initial = {[Symbol.toPrimitive](hint) {
    effect('numeric', hint);
    return 7;
  }};
  if (kind === 'bigint') initial = 8n;
  if (kind === 'symbol') initial = Symbol('not numeric');
  const box = new Proxy({
    next() { return effect('next', 'tail'); },
    save(value) { saved.push(value); effect('save', Object.getOwnPropertyDescriptors(value)); },
    caught(error) {
      assert.ok(error === marker || error instanceof TypeError);
      effect('caught', error === marker ? 'effect exception' : error.name);
    },
  }, {
    set(_, key, value) { effect('set', [key, value]); return true; },
  });
  const invoke = create(initial);
  const results = [];
  for (let i = 0; i < 2; ++i) {
    try {
      const result = invoke(box);
      // Each execution supplies its own coercion object or symbol. Check
      // identity against that input before comparing the two executions.
      results.push((kind === 'convert' || kind === 'symbol') && result === initial
        ? {returnsOriginalInput: true} : result);
    }
    catch (exception) {
      if (exception !== marker) assert.ok(exception instanceof TypeError);
      results.push(exception === marker ? 'effect exception' : 'TypeError');
    }
  }
  return {events, results, distinctArrays: new Set(saved).size};
}

let comparisons = 0;
try {
  for (const [name, body] of cases) {
    const text = `export function create(index) { return box => { ${body} }; }`;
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
      const record = records.find(row => row.planned_source?.endsWith(`/${stem}.mjs`));
      assert.ok(record, stem);
      assert.equal(record.source_complete, true, stem + JSON.stringify(record.source_failure));
      const recovered = await moduleOf(readFileSync(join(output, record.source), 'utf8'));
      for (const value of [0, -0, 1.75, NaN, '3', null, 'convert', 'bigint', 'symbol']) {
        for (const errorAt of [null, 'numeric', 'set', 'save', 'next', ...(name === 'caught' ? ['caught'] : [])]) {
          assert.deepEqual(observe(recovered.create, value, errorAt), observe(original.create, value, errorAt),
            `${stem} value=${value} throws=${errorAt}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(JSON.stringify({comparisons}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
