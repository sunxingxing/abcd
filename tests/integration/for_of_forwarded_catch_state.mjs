// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-forwarded-catch-state-'));

const inner = `try {
  resource = api.open(0);
  await api.work(resource);
  resource = api.open(1);
  api.work(resource);
} catch (error) { throw error; }`;
const cleanup = 'catch (error) { if (resource) api.close(resource); throw error; }';
const variants = [
  ['catch', inner, cleanup, [0, 2]],
  ['finally', inner, 'finally { if (resource) api.close(resource); }', [0, 2]],
  ['relay', `try { ${inner} } catch (error) { throw error; }`, cleanup, [0]],
  ['payload-only', inner, 'catch (error) { api.close(error); throw error; }', [0, 2]],
];
const cases = variants.map(([name, body, handler, levels]) => ({
  name, levels,
  source: `export async function run(api, seq) {
    let resource;
    try { ${body} } ${handler}
    for (const item of seq) { if (api.step(item)) break; }
  }`,
}));
// A break in finally can carry the enclosing completion directly or
// through a private close copy. A throwing initializer must still rethrow
// the original payload after an inner catch handles a different failure.
for (const pending of [false, true]) for (const copied of [false, true]) {
  cases.push({
    name: `completion-${pending ? 'pending' : 'normal'}-${copied ? 'copy' : 'direct'}`,
    levels: [0, 2],
    source: `export async function run(api, seq) {
      let resource = api.open(0);
      try { resource = ${pending ? 'api.open(1)' : '1'}; } finally {
        try {
          for (const item of seq) { if (api.step(item)) break; ${copied ? 'api.open(item);' : ''} }
          api.close(resource);
          for (const other of seq) { api.open(other); }
        } catch (error) { api.close(error); }
        api.close(resource);
      }
      return resource;
    }`,
  });
}

async function observe(run, failure, stop) {
  const events = [];
  const error = {};
  const cleanupError = {};
  function note(stage, value) {
    events.push([stage, value === error ? 'original error' : value]);
    if (stage === failure) throw error;
  }
  const api = {
    open(id) {
      note(`open:${id}`);
      if (id === 1 && failure === 'pending-and-close') throw error;
      if (id === 1 && failure === 'throw-undefined') throw undefined;
      return {id};
    },
    work({id}) {
      if (failure === 'reject' && id === 0) return Promise.reject(error);
      note(`work:${id}`);
      if (failure === 'cleanup-error' && id === 1) throw error;
    },
    close(value) {
      note('cleanup', value === cleanupError ? 'close error' :
        value === error ? value : value?.id ?? value);
      if (failure === 'cleanup-error') throw cleanupError;
    },
    step(value) { note('step', value); return value === stop; },
  };
  const sequence = {[Symbol.iterator]() {
    note('iterator');
    let n = 0;
    return {
      next() { note('next', n); return n < 2 ? {done: false, value: ++n} : {done: true}; },
      get return() { note('read return'); return () => {
        note('close iterator');
        if (failure === 'pending-and-close') throw cleanupError;
        return {};
      }; },
    };
  }};
  try {
    const value = await run(api, sequence);
    return {events, result: 'return', value};
  } catch (caught) {
    if (failure === 'throw-undefined' && caught === undefined) return {events, result: 'threw undefined'};
    assert.ok(caught === error || caught === cleanupError, `unexpected exception: ${caught}`);
    return {events, result: caught === error ? 'original error' : 'cleanup error'};
  }
}

let comparisons = 0;
try {
  for (const {name, source, levels} of cases) {
    const path = join(directory, `${name}.js`);
    writeFileSync(path, source);
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    for (const level of levels) {
      const label = `${name}-O${level}`;
      const abc = join(directory, `${label}.abc`);
      const output = join(directory, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, path]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const failure of [undefined, 'open:0', 'open:1', 'work:0', 'work:1', 'reject',
        'cleanup-error', 'read return', 'close iterator', 'pending-and-close', 'throw-undefined']) {
        for (const stop of [undefined, 1]) {
          assert.deepEqual(await observe(recovered, failure, stop), await observe(original, failure, stop), label);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} catch-state and iterator comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
