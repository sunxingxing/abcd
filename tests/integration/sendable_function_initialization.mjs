// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const [check, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-sendable-function-initialization-'));
const run = (command, args) => {
  const result = spawnSync(command, args, { encoding: 'utf8', timeout: 30000 });
  assert.ifError(result.error);
  assert.equal(result.status, 0, result.stdout + result.stderr);
};
const functions = [
  'function first() { "use sendable"; return 7; }',
  'function second() { "use sendable"; return 9; }',
];
const cloned = 'export function worker() { "use sendable"; return [first, second]; }';
try {
  for (const reader of [
    'export function read(call) { return call(first, second); }',
    'export async function read(call) { return await call(first, second); }',
  ]) {
    for (const position of [0, 1, 2]) {
      const program = functions.slice();
      program.splice(position, 0, reader);
      program.push(cloned);
      const source = join(directory, 'fixture.ts');
      const abc = join(directory, 'fixture.abc');
      writeFileSync(source, program.join('\n'));
      for (const level of [0, 2]) {
        run(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
          `--opt-level=${level}`, `--output=${abc}`, source]);
        run(check, ['--sendable-function-family', abc]);
      }
    }
  }
} finally {
  rmSync(directory, { recursive: true, force: true });
}
