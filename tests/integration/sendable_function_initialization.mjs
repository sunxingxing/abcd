// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';

const [check, compiler, exporter] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-sendable-function-initialization-'));
const run = (command, args) => {
  const result = spawnSync(command, args, { encoding: 'utf8', timeout: 30000 });
  assert.ifError(result.error);
  assert.equal(result.status, 0, result.stdout + result.stderr);
  return result.stdout;
};
const functions = [
  'function first() { "use sendable"; return firstValue; }',
  'function second(value) { "use sendable"; return 9 + value; }',
];
const cloned = 'export function worker() { "use sendable"; return [first, second]; }';
const load = (source, label) => {
  const file = join(directory, label + '.mjs');
  writeFileSync(file, source);
  return import(pathToFileURL(file));
};
const observe = async ({ read, worker }) => {
  const [first, second] = worker();
  const events = [];
  const call = (a, b) => {
    events.push('call');
    assert.equal(a, first);
    assert.equal(b, second);
    return [a.name, a.length, a(), b.name, b.length, b(4)];
  };
  Object.defineProperty(call, 'read', { get() {
    events.push('lookup');
    return function (...args) {
      assert.equal(this, call);
      return call(...args);
    };
  } });
  const result = await read(call);
  const error = new Error('call failed');
  const fail = () => { throw error; };
  Object.defineProperty(fail, 'read', { get() { throw error; } });
  try {
    await read(fail);
    assert.fail('the supplied error must propagate');
  } catch (caught) {
    assert.equal(caught, error);
  }
  return { result, events };
};
const sendableEvents = assembly => [...assembly.matchAll(
  /\b(?:wide)?(?:newsendableenv|stsendablevar|ldsendablevar)\b[^\n]*/g,
)].map(event => event[0].trim());
try {
  writeFileSync(join(directory, 'constants.mjs'), 'export const firstValue = 7;');
  let fixture = 0;
  for (const reader of [
    'export function read(call) { return call(first, second); }',
    'export async function read(call) { return await call(first, second); }',
    'export async function read(owner) { return await owner.read(first, second, 3); }',
  ]) {
    for (const position of [0, 1, 2]) {
      const program = functions.slice();
      program.splice(position, 0, reader);
      program.push(cloned);
      program.unshift('import { firstValue } from "./constants.mjs";');
      const source = join(directory, 'fixture.ts');
      const abc = join(directory, 'fixture.abc');
      const original = program.join('\n');
      writeFileSync(source, original);
      for (const level of [0, 2]) {
        const options = ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
          '--dump-assembly', `--opt-level=${level}`];
        const assembly = run(compiler, [...options, `--output=${abc}`, source]);
        run(check, ['--sendable-function-family', abc]);
        const out = join(directory, `source-${fixture}`);
        run(exporter, ['d', abc, '-o', out, '--workers', '8', '--debug-artifacts']);
        const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
        const [record] = manifest.records.filter(entry => entry.source_status !== 2);
        assert.ok(record?.source_complete, JSON.stringify(record));
        const emitted = join(out, record.source);
        const recovered = readFileSync(emitted, 'utf8');
        const roundTrip = join(directory, 'round-trip.abc');
        const rebuilt = run(compiler, [...options, `--output=${roundTrip}`, emitted]);
        assert.deepEqual(sendableEvents(rebuilt).sort(), sendableEvents(assembly).sort());
        run(check, ['--sendable-function-family', roundTrip]);
        assert.deepEqual(await observe(await load(recovered, `recovered-${fixture}`)),
          await observe(await load(original, `original-${fixture}`)));
        ++fixture;
      }
    }
  }
} finally {
  rmSync(directory, { recursive: true, force: true });
}
