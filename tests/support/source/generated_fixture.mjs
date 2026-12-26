// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import {readFileSync, realpathSync} from 'node:fs';

const digest = value => createHash('sha256').update(value).digest('hex');

// Standalone invocation still generates afresh. Under CTest, a missing, damaged
// or stale publication fails; it cannot silently substitute old source. Other
// emitter modes (scale/chains/units/phased) remain independent executions.
export function generatedSource(executable, args, options, path = process.env.ABCD_SOURCE_FIXTURE) {
  if (!path) return execFileSync(executable, args, options);
  const artifact = JSON.parse(readFileSync(path, 'utf8'));
  assert.equal(artifact.version, 1);
  assert.equal(artifact.identity.executable, realpathSync(executable));
  assert.equal(artifact.identity.binary, digest(readFileSync(executable)), 'stale producer');
  if (JSON.stringify(artifact.identity.args) !== JSON.stringify(args)) {
    return execFileSync(executable, args, options);
  }
  assert.equal(digest(artifact.stdout), artifact.digest, 'damaged generated source');
  assert.equal(options.encoding, 'utf8');
  assert.ok(Buffer.byteLength(artifact.stdout) <= options.maxBuffer, 'generated source exceeds consumer limit');
  return artifact.stdout;
}
