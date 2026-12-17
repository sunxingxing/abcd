// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {fileURLToPath} from 'node:url';

const [structure, semantic] = process.argv.slice(2);
const integration = fileURLToPath(new URL('../integration/', import.meta.url));
const dir = mkdtempSync(join(tmpdir(), 'abcd test dependencies '));
try {
  const file = join(dir, 'invalid.abc');
  const run = (script, args, env = {}) => {
    const result = spawnSync(process.execPath, [join(integration, script), ...args], {
      env: {...process.env, ...env}, encoding: 'utf8',
    });
    assert.ifError(result.error);
    assert.equal(result.signal, null);
    return result;
  };
  const sample = () => run('for_in_evaluation.mjs', [structure, semantic, file]);
  const missing = sample();
  assert.equal(missing.status, 77);
  assert.match(missing.stderr, /Missing external sample/);
  writeFileSync(file, 'invalid ABC');
  const corrupt = sample();
  assert.equal(corrupt.status, 1, corrupt.stderr);
  assert.match(corrupt.stderr, /AssertionError/);
  const mismatch = run('call_spread.mjs', [structure, '', join(integration, 'fixtures/call_spread')],
                       {ABCD_PINNED_ES2ABC: file});
  assert.equal(mismatch.status, 1, mismatch.stderr);
  assert.match(mismatch.stderr, /AssertionError/);
} finally {
  rmSync(dir, {recursive: true, force: true});
}
