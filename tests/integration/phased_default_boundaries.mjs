// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-phased-default-boundary-'));
const programs = [
  ['empty', 'export async function run(tag, unused = undefined) {}'],
  ['argument', 'export async function run(tag, unused = undefined) {return tag;}'],
  ['literal', 'export async function run(tag, used = 8) {return used;}'],
  ['allocation', 'export async function run(tag, used = []) {return used;}'],
  ['mixed', 'export async function run(tag = 8, unused = undefined) {return tag;}'],
  ['method', 'export class Runner {async run(tag, unused = undefined) {return tag;}}'],
  ['effects', 'export async function run(tag, used = tag()) {return used;}'],
  ['captured', 'export async function run(tag, used = 8) {const read = () => used; await 0; return read();}'],
  ['generator', 'export async function* run(tag, unused = undefined) {}'],
];

function entry(module) {
  return module.Runner ? new module.Runner().run : module.run;
}

async function observe(run, name, supplied, fault) {
  let calls = 0;
  const marker = new Error('default threw');
  const tag = name === 'effects' ? () => {
    calls++;
    if (fault) throw marker;
    return 14;
  } : 9;
  const args = [tag, ...supplied];
  if (name === 'mixed') args[0] = supplied[0];
  try {
    const result = run(...args);
    const value = name === 'generator' ? [await result.next(), await result.next()] : await result;
    return {value, calls};
  } catch (error) {
    assert.equal(error, marker);
    return {threw: true, calls};
  }
}

let comparisons = 0;
try {
  for (const [name, program] of programs) {
    const source = join(directory, name + '.js');
    writeFileSync(source, program);
    const original = entry(await import('data:text/javascript,' + encodeURIComponent(program)));
    for (const subversion of ['beta1', 'beta3']) for (const optimization of [0, 1, 2]) {
      const label = `${name}-${subversion}-O${optimization}`;
      const output = join(directory, label), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=12',
        '--target-api-sub-version=' + subversion, `--opt-level=${optimization}`, `--output=${abc}`, source]);
      const profile = [...readFileSync(abc).subarray(12, 16)];
      assert.deepEqual(profile, [12, 0, subversion === 'beta1' ? 2 : 6, 0], label);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      if (name === 'generator' && optimization > 0 && !row?.source_complete) {
        // Older generator entries can lack a provable invocation initializer.
        // The exporter must report the refusal without publishing a body.
        assert.equal(row?.source_status, 3, label);
        assert.equal(row.source, undefined, label);
        assert.ok(row.source_failure?.causes.some(cause =>
          cause.domain.endsWith('GeneratorCompletionCheck') ||
          (cause.domain.endsWith('PhasedParameterError') && cause.value === 3)),
        `${label} ${JSON.stringify(row.source_failure)}`);
        continue;
      }
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = entry(await import(pathToFileURL(join(output, row.source))));
      assert.equal(recovered.length, original.length, label);
      for (const supplied of [[], [undefined], [null], [7]]) for (const fault of [false, true]) {
        assert.deepEqual(await observe(recovered, name, supplied, fault),
          await observe(original, name, supplied, fault), label);
        comparisons++;
      }
      if (name === 'allocation') {
        const explicit = [];
        assert.equal(await recovered(1, explicit), explicit, label);
        const saved = await recovered(1);
        saved.push('first');
        assert.deepEqual(await recovered(1), [], label);
      }
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
console.log(JSON.stringify({comparisons}));
