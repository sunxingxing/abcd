// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(process.cwd(), 'module-publication-'));
try {
  for (const level of [0, 1]) {
    const input = join(root, 'input.js');
    const abc = join(root, 'input.abc');
    const output = join(root, 'output-' + level);
    writeFileSync(input, `
      export function double(n) { return n + n; }
      export function triple(n) { return double(n) + n; }
      export const total = await Promise.resolve(triple(7));
    `);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
      '--target-api-version=24', '--opt-level=' + level, '--output=' + abc, input]);
    execFileSync(engine, ['d', abc, '-o', output, '--debug-artifacts', '--workers', '8']);
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json')));
    const records = manifest.records.filter(row => row.source_status !== 2);
    assert.equal(records.length, 1);
    const [record] = records;
    assert.equal(record.source_status, 5, JSON.stringify(record));
    const file = join(output, record.approximate_source);
    assert.match(readFileSync(file, 'utf8'), /APPROXIMATE.*module evaluation/);
    const published = await import(pathToFileURL(file));
    assert.equal(published.total, 21);
    assert.equal(published.triple(4), 12);
    assert.equal(published.double(5), 10);
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
