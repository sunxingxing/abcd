// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync, spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [tool, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'patch-module-'));
try {
  for (const opt of [0, 1, 2]) {
    const input = join(root, 'program.js');
    const symbols = join(root, 'symbols-' + opt);
    const options = ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
      '--record-name=delta', '--opt-level=' + opt];
    const unchanged = 'let offset = 4; export function unchanged() { return 22; }';
    writeFileSync(input, unchanged + 'export function calculate(x) { return x + offset; }');
    execFileSync(compiler, [...options, '--dump-symbol-table=' + symbols,
      '--output=' + symbols + '.abc', input]);
    for (const variant of ['cold', 'hot', 'branch']) {
      const prefix = join(root, variant + opt);
      const change = variant === 'branch' ? 'if (x) { amount = 7; }' : 'amount += 2;';
      writeFileSync(input, unchanged + 'let amount = 3; export function calculate(x) { ' +
        change + ' return amount + x + offset; }');
      execFileSync(compiler, [...options, '--input-symbol-table=' + symbols, '--generate-patch',
        ...(variant === 'hot' ? [] : ['--cold-fix']), '--output=' + prefix + '.abc', input]);
      const check = spawnSync(tool, ['d', prefix + '.abc', '-o', prefix, '--debug-artifacts'], {stdio: 'pipe'});
      assert.equal(check.status, variant === 'branch' ? 3 : 0, String(check.stderr));
      const record = JSON.parse(readFileSync(join(prefix, 'manifest.json'))).records.find(r => r.source_status !== 2);
      assert.equal(record.source_complete, false);
      if (variant === 'branch') {
        assert.equal(record.source_status, 3);
        continue;
      }
      assert.equal(record.source_status, 4, JSON.stringify(record));
      const path = join(prefix, record.incomplete_source);
      const text = readFileSync(path, 'utf8');
      assert.match(text, /INCOMPLETE/);
      assert.match(text, /export unchanged requires the base module/);
      const module = await import(pathToFileURL(path));
      assert.deepEqual(Object.keys(module), ['calculate']);
      if (variant === 'cold') {
        assert.equal(module.calculate(1), 10);
        assert.equal(module.calculate(2), 13);
      } else {
        assert.match(text, /requires external patch storage/);
        assert.match(text, /requires the original lexical environment/);
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
