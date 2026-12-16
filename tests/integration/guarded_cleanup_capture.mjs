// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [decompiler, compiler] = process.argv.slice(2);
const dir = mkdtempSync(join(tmpdir(), 'abcd-cleanup-capture-'));
const NativeReferenceError = ReferenceError;

function fixture({conditional, forwarded, observeWrite}) {
  const callback = forwarded ? '(() => () => token)()' : '() => token';
  const cleanup = conditional ? 'if (host.enabled()) { const token = host.schedule(() => host.cancel(token)); }'
    : `const token = host.schedule(${callback});${observeWrite ? ' host.observe(token);' : ''}`;
  return `export function run(host) {
  try { return host.normal(); }
  catch (error) { return host.recover(error); }
  finally { ${cleanup} }
}`;
}

function reference(host, {conditional, observeWrite}) {
  // The SDK includes the first two cleanup copies inside their respective
  // protected bytecode intervals. Their failures enter the next handler.
  const hole = {};
  let token = hole;
  const read = () => {
    if (token === hole) throw new NativeReferenceError();
    return token;
  };
  const cleanup = () => {
    if (!conditional || host.enabled()) {
      token = host.schedule(conditional ? () => host.cancel(read()) : () => read());
      if (observeWrite) host.observe(token);
    }
  };
  try {
    try {
      const result = host.normal();
      cleanup();
      return result;
    } catch (error) {
      const result = host.recover(error);
      cleanup();
      return result;
    }
  } catch (error) {
    cleanup();
    throw error;
  }
}

function observe(run, mode, scheduleFailures, enabled, undefinedValue) {
  const objects = new Map();
  const token = label => {
    const value = {};
    objects.set(value, label);
    return value;
  };
  const normal = token('normal result'), recovered = token('catch result');
  const initial = token('initial error'), second = token('catch error');
  const errors = ['first', 'second', 'third'].map(step => token(step + ' cleanup error'));
  const payload = undefinedValue ? undefined : token('committed value');
  const callbacks = [];
  const trace = [];
  const value = item => {
    assert.ok(item === undefined || objects.has(item));
    return item === undefined ? 'undefined' : objects.get(item);
  };
  const invoke = fn => {
    try {
      return ['return', value(fn())];
    } catch (error) {
      return ['throw', error instanceof NativeReferenceError ? 'TDZ' : value(error)];
    }
  };
  let attempts = 0;
  const host = {
    normal() {
      trace.push(['normal']);
      if (mode !== 'normal') throw initial;
      return normal;
    },
    recover(error) {
      trace.push(['recover', value(error)]);
      if (mode === 'throw') throw second;
      return recovered;
    },
    enabled() {
      trace.push(['enabled']);
      return enabled;
    },
    schedule(callback) {
      trace.push(['schedule', attempts]);
      callbacks.push(callback);
      trace.push(['before store', callbacks.map(invoke)]);
      const index = attempts++;
      if (scheduleFailures & (1 << index)) throw errors[index];
      return payload;
    },
    cancel(handle) {
      trace.push(['cancel', value(handle)]);
      return handle;
    },
    observe(handle) {
      trace.push(['observe', value(handle)]);
    },
  };
  const result = invoke(() => run(host));
  return {result, trace, escaped: callbacks.map(invoke)};
}

try {
  const cases = [
    {name: 'plain'},
    {name: 'conditional', conditional: true},
    {name: 'forwarded', forwarded: true},
    {name: 'owner-read', observeWrite: true},
  ];
  for (const scenario of cases) {
    for (const level of [0, 1, 2]) {
      for (const api of [18, 24]) {
        const stem = join(dir, `cleanup-${scenario.name}-${level}-${api}`);
        const input = stem + '.js', abc = stem + '.abc';
        const out = stem + '-source';
        const compile = (source, output) => execFileSync(compiler, ['--extension=js', '--module',
          '--merge-abc', `--target-api-version=${api}`, `--opt-level=${level}`, '--record-name=cleanup',
          `--output=${output}`, source], {timeout: 30_000});
        writeFileSync(input, fixture(scenario));
        compile(input, abc);
        execFileSync(decompiler, [abc, out, '--workers', '8', '--debug-artifacts'], {timeout: 30_000});
        const {records} = JSON.parse(readFileSync(join(out, 'manifest.json')));
        const record = records.find(row => row.source_status !== 2);
        assert.equal(record.source_status, 0, JSON.stringify(record));
        const path = join(out, record.source);
        const {run} = await import(pathToFileURL(path));
        // The SDK parser requires an identifier for this known export alias.
        const recompile = stem + '-emitted.js';
        writeFileSync(recompile, readFileSync(path, 'utf8').replace(/ as "run"(?=[, }])/g, ' as run'));
        compile(recompile, stem + '-emitted.abc');
        for (const mode of ['normal', 'caught', 'throw'])
          for (const mask of [0, 1, 2, 3, 4, 7])
            for (const enabled of [false, true])
              for (const undefinedValue of [false, true]) {
                const runReference = host => reference(host, scenario);
                assert.deepEqual(observe(run, mode, mask, enabled, undefinedValue),
                  observe(runReference, mode, mask, enabled, undefinedValue));
              }
      }
    }
  }
} finally {
  rmSync(dir, {recursive: true, force: true});
}
