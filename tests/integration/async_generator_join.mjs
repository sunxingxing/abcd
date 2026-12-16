// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, compiler] = process.argv.slice(2);
const dir = mkdtempSync(join(tmpdir(), 'abcd-await-join-'));
const cases = [
  'if (flag) await input; yield flag;',
  'yield 1; if (flag) await input; yield 2;',
  'if (flag) await input; else await flag; yield input;',
  'if (flag) await input; return flag;',
];

async function observe(run, flag, fail) {
  const trace = [];
  const marker = new Error();
  const input = {then(resolve, reject) {
    trace.push('await');
    if (fail) reject(marker);
    else resolve(3);
  }};
  const iterator = run(flag, input);
  try {
    for (;;) {
      const step = await iterator.next();
      trace.push(step);
      if (step.done) break;
    }
  } catch (error) {
    assert.equal(error, marker);
    trace.push('rejected');
    assert.deepEqual(await iterator.next(), {done: true, value: undefined});
  }
  return trace;
}

try {
  const source = join(dir, 'branch.js');
  for (const [index, body] of cases.entries()) {
    const code = `export async function* run(flag, input) { ${body} }`;
    const original = await import('data:text/javascript,' + encodeURIComponent(code));
    writeFileSync(source, code);
    for (const opt of [0, 1, 2]) {
      const out = join(dir, `case-${index}-O${opt}`);
      const abc = out + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=12',
        '--opt-level=' + opt, '--output=' + abc, source]);
      execFileSync(structure, [abc, out, '--debug-artifacts', '--workers', '8']);
      const row = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.find(r => r.source_status !== 2);
      assert.ok(row?.source_complete, JSON.stringify(row?.source_failure));
      const recovered = await import('data:text/javascript,' + encodeURIComponent(readFileSync(join(out, row.source), 'utf8')));
      for (const flag of [false, true]) for (const fail of [false, true]) {
        assert.deepEqual(await observe(recovered.run, flag, fail), await observe(original.run, flag, fail), body);
      }
    }
  }
} finally {
  rmSync(dir, {recursive: true, force: true});
}
