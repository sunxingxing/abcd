// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync, spawnSync} from 'node:child_process';
import {existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-deferred-decision-cells-'));

const guarded = (initialize) => `if (!skip) {
    ${initialize}
    if (choose(cell)) return publish(1);
  }
  return publish(null);`;
const protect = (body) => `try { ${body} } catch (error) { return error; }`;
const fixtures = {
  awaited: protect(guarded('const cell = await read(() => cell);')),
  direct: protect(guarded('const cell = read(() => cell);')),
  outsideHandler: guarded('const cell = await read(() => cell);'),
  twoCells: protect(`if (!skip) {
    const first = await read(() => first);
    const second = await read(() => second);
    if (choose(first, second)) return publish(1);
  }
  return publish(null);`),
  ordinaryClosure: protect(guarded('const cell = await read(() => 5);')),
  earlyReturn: protect(`if (skip) return publish(null);
    const cell = await read(() => cell);
    if (!choose(cell)) return publish(null);
    return publish(cell);`),
  finallyGate: `try { ${guarded('const cell = await read(() => cell);')} } finally { publish(null); }`,
  lateFallback: protect(`if (!skip) {
    const cell = await read(() => cell);
    if (choose(cell)) return publish(cell);
  }
  return publish(null);`),
};

const marker = {};
async function observe(run, skip, chosen, fault, asynchronous) {
  const events = [], readers = [];
  const values = [Object.freeze({id: 0}), Object.freeze({id: 1})];
  const sample = (getter) => {
    try { return getter(); }
    catch (error) {
      if (error instanceof ReferenceError) return 'tdz';
      throw error;
    }
  };
  const step = (label) => {
    events.push(label);
    if (fault === label) throw marker;
  };
  function read(getter) {
    const index = readers.length;
    readers.push(getter);
    events.push(['before', sample(getter)]);
    step(`read ${index}`);
    if (!asynchronous) return values[index];
    return Promise.resolve().then(() => {
      events.push(['pending', sample(getter)]);
      step(`resolve ${index}`);
      return values[index];
    });
  }
  function choose(...seen) {
    for (const [index, value] of seen.entries()) assert.equal(value, values[index]);
    step('choose');
    return chosen;
  }
  function publish(value) {
    if (value !== null && value !== 1) assert.ok(values.includes(value));
    step('publish');
    return value;
  }
  let result;
  try { result = ['return', await run(skip, read, choose, publish)]; }
  catch (value) {
    if (value !== marker) throw value;
    result = ['throw', value];
  }
  return {events, result, after: readers.map(sample)};
}

let comparisons = 0;
try {
  for (const [name, body] of Object.entries(fixtures)) {
    const source = join(directory, name + '.js');
    const text = `export async function run(skip, read, choose, publish) { ${body} }\n`;
    writeFileSync(source, text);
    const original = (await import('data:text/javascript,' + encodeURIComponent(text))).run;
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `${name}-${api}-O${level}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, source]);
      const exported = spawnSync(engine, ['d', abc, '-o', output, '--workers', '8', '--debug-artifacts']);
      assert.ifError(exported.error);
      const manifest = join(output, 'manifest.json');
      assert.ok(existsSync(manifest), `${label}: ${exported.stderr}`);
      const {records} = JSON.parse(readFileSync(manifest, 'utf8'));
      const record = records.find(record => record.source_status !== 2);
      if (name === 'lateFallback' && record?.source_failure && !record.source_complete) continue;
      assert.ok(record?.source_complete, `${label}: ${JSON.stringify(record?.source_failure)}`);
      assert.equal(exported.status, 0, label);
      const recovered = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const skip of [false, true]) for (const chosen of [false, true]) {
        for (const fault of [null, 'read 0', 'resolve 0', 'read 1', 'resolve 1', 'choose', 'publish']) {
          assert.deepEqual(await observe(recovered, skip, chosen, fault, name !== 'direct'),
            await observe(original, skip, chosen, fault, name !== 'direct'), label);
          ++comparisons;
        }
      }
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
console.log(`${comparisons} deferred decision behavior comparisons passed.`);
