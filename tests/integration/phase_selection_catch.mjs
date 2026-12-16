// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const source = `
export function saved(first, check, object, warn) {
  let result;
  try {
    const prior = first();
    result = check() && prior === object.branch.value;
  } catch (error) {
    warn(error);
    return false;
  }
  return result;
}
export function inside(first, check, object, warn) {
  try {
    const prior = first();
    return check() && prior === object.branch.value;
  } catch (error) {
    warn(error);
    return false;
  }
}
export function outside(first, check, object, warn) {
  let prior;
  let enabled;
  try {
    prior = first();
    enabled = check();
  } catch (error) {
    warn(error);
    return false;
  }
  return enabled && prior === object.branch.value;
}
export function forwarded(first, check, object, warn) {
  const selected = check() ? 7 : 9;
  let saved = 0;
  try {
    first();
    saved = selected;
    try {
      return object.branch.value;
    } catch (error) {
      warn(error);
      return object.retry();
    }
  } catch (error) {
    warn(error);
    return saved;
  }
}
`;

function observe(run, enabled, fault) {
  const effects = [];
  const failure = new Error('read failed');
  const at = (site, value) => {
    effects.push(site);
    if (site === fault || (site === 'value' && (fault === 'getter' || fault === 'call'))) throw failure;
    return value;
  };
  const nested = {get value() { return at('value', 7); }};
  const object = {
    get branch() { return at('branch', nested); },
    get retry() {
      return at('getter', function () {
        assert.equal(this, object);
        return at('call', 11);
      });
    },
  };
  const warn = error => effects.push(error === failure ? 'caught' : 'unexpected error');
  try {
    const result = run(() => at('first', 7), () => at('check', enabled), object, warn);
    return {effects, result};
  } catch (error) {
    assert.equal(error, failure);
    return {effects, escaped: true};
  }
}

// The comparison is pure, but both getters belong to its arm. A false test
// skips them, and the original try boundary decides where their throws go.
const root = mkdtempSync(join(tmpdir(), 'abcd-phase-selection-catch-'));
try {
  const fixture = join(root, 'fixture.mjs');
  writeFileSync(fixture, source);
  const original = await import(pathToFileURL(fixture));
  for (const opt of [0, 1, 2]) {
    const abc = join(root, `O${opt}.abc`);
    const out = join(root, `O${opt}`);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
      `--opt-level=${opt}`, `--output=${abc}`, fixture]);
    execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record?.source_status, 0, JSON.stringify(record));
    const recovered = await import(pathToFileURL(join(out, record.source)));
    for (const name of ['saved', 'inside', 'outside', 'forwarded']) {
      const faults = [null, 'first', 'check', 'branch', 'value'];
      if (name === 'forwarded') faults.push('getter', 'call');
      for (const enabled of [false, true]) for (const fault of faults) {
        assert.deepEqual(observe(recovered[name], enabled, fault), observe(original[name], enabled, fault),
          `O${opt} ${name}, enabled=${enabled}, thrown at ${fault}`);
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
