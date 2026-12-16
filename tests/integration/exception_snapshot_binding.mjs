// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, build] = process.argv.slice(2);
const work = mkdtempSync(join(build, 'abcd-exception-snapshot-binding-'));
const dependency = `export let initial = 7;
export function set(value) { initial = value; }`;

function body(initial) {
  return `let count = ${initial};
  try {
    for (const item of items) {
      if (!item.changed) continue;
      count += await work(item);
    }
  } catch (error) {
    return [count, error];
  }
  return [count];`;
}

const shapes = {
  module: `import { initial } from './dep.mjs';
export async function run(items, work, seed) { ${body('initial')} }`,
  capture: `export function make(seed) { return async (items, work) => { ${body('seed')} }; }`,
  parameter: `export async function run(items, work, seed) { ${body('seed')} }`,
};

async function observe(run, set, changed, failure) {
  const log = [];
  const error = new Error(failure);
  set(7);
  const items = changed.map((changed, index) => ({changed, index}));
  const result = await run(items, async item => {
    log.push(item.index);
    set(70 + item.index);
    await Promise.resolve();
    if (item.index === failure) throw error;
    return item.index + 1;
  }, 7);
  if (result.length === 2) assert.equal(result[1], error);
  return {log, count: result[0], threw: result.length === 2};
}

try {
  const dep = join(work, 'dep.mjs');
  writeFileSync(dep, dependency);
  const expectedSet = (await import(pathToFileURL(dep))).set;
  for (const [shape, source] of Object.entries(shapes)) {
    const input = join(work, `${shape}.mjs`);
    writeFileSync(input, source);
    const original = await import(pathToFileURL(input));
    for (const level of [0, 1, 2]) {
      const abc = join(work, `${shape}-O${level}.abc`);
      const out = join(work, `${shape}-O${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, JSON.stringify(record?.source_failure));
      const file = join(out, record.source);
      const text = readFileSync(file, 'utf8');
      if (shape === 'module') {
        assert.equal(text.match(/\binitial\b/g)?.length, 2, 'one import and one read before the try');
      } else if (shape === 'capture') {
        const capture = text.match(/let (local\d+) = arg0;/)?.[1];
        assert.ok(capture, 'enclosing capture');
        assert.equal(text.split(capture).length - 1, 2, 'one declaration and one read before the try');
      }
      const emittedDep = join(dirname(file), 'dep.mjs');
      writeFileSync(emittedDep, dependency);
      const recovered = await import(pathToFileURL(file));
      const recoveredSet = (await import(pathToFileURL(emittedDep))).set;
      const before = shape === 'capture' ? original.make(7) : original.run;
      const after = shape === 'capture' ? recovered.make(7) : recovered.run;
      for (const changed of [[], [false, false], [true, false, true], [true, true]]) {
        for (const failure of [-1, 0, 1, 2]) {
          assert.deepEqual(await observe(after, recoveredSet, changed, failure),
            await observe(before, expectedSet, changed, failure), JSON.stringify({shape, level, changed, failure}));
        }
      }
    }
  }
} finally {
  rmSync(work, {recursive: true, force: true});
}
