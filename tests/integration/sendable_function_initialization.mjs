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
const run = (command, args, expectedStatus = 0) => {
  const result = spawnSync(command, args, { encoding: 'utf8', timeout: 30000 });
  assert.ifError(result.error);
  assert.equal(result.status, expectedStatus, result.stdout + result.stderr);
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
const classReaders = [
  ['ordinary method', 'export class Reader { read(call) { return call(first, second); } }',
    (Reader, call) => new Reader().read(call)],
  ['static method', 'export class Reader { static read(call) { return call(first, second); } }',
    (Reader, call) => Reader.read(call)],
  ['constructor', 'export class Reader { value; constructor(call) { this.value = call(first, second); } }',
    (Reader, call) => new Reader(call).value],
  ['Sendable method', 'export class Reader { "use sendable"; read(call) { return call(first, second); } }',
    (Reader, call) => new Reader().read(call)],
  ['Sendable method closure', `export class Reader {
    "use sendable";
    read() { return (call) => call(first, second); }
  }`, (Reader, call) => new Reader().read()(call)],
  ['nested Sendable function', `export function Reader() {
    "use sendable";
    return function read(call) { "use sendable"; return call(first, second); };
  }`, (Reader, call) => Reader()(call)],
];
const observeReader = ({ Reader }, invoke) => {
  const reference = invoke(Reader, (a, b) => [a, b]);
  const behavior = invoke(Reader, (a, b) => {
    assert.equal(a, reference[0]);
    assert.equal(b, reference[1]);
    return [a.name, a.length, a(), b.name, b.length, b(4)];
  });
  const error = new Error('reader callback failed');
  assert.throws(() => invoke(Reader, () => { throw error; }), caught => caught === error);
  return behavior;
};
try {
  writeFileSync(join(directory, 'constants.mjs'), 'export const firstValue = 7;');
  // Both kinds of declaration share the entry head. A lexical read
  // in a Sendable function must not borrow the proof for a module slot.
  for (const level of [0, 1, 2]) {
    for (const [label, expression, prefix] of [
      ['single', 'add(5)', ''],
      ['sparse', 'add(7)', 'export function make() { "use sendable"; return new Box(); }'],
      ['chain', 'add(twice(3))', 'function twice(n) { "use sendable"; return n * 2; }'],
      ['lexical', 'add(5)', 'const external = 4;'],
    ]) {
      const reject = label === 'lexical';
      const original = reject ? `${prefix} export function make() { "use sendable"; return external; }` : `${prefix}
        function add(n) { "use sendable"; return n + 1; }
        class Box { constructor() { "use sendable"; this.total = ${expression}; } }
        ${label === 'sparse' ? '' : 'export function make() { "use sendable"; return new Box(); }'}`;
      const id = label + level;
      const source = join(directory, id + (reject ? '.js' : '.ts'));
      const abc = join(directory, id + '.abc');
      const out = join(directory, id);
      const options = ['--module', '--merge-abc', reject ? '--extension=js' : '--extension=ts', '--target-api-version=18',
        '--dump-assembly', `--opt-level=${level}`];
      writeFileSync(source, original);
      const assembly = run(compiler, [...options, `--output=${abc}`, source]);
      run(exporter, ['d', abc, '-o', out, '--debug-artifacts'], reject ? 3 : 0);
      const { records } = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(entry => entry.source_status !== 2);
      assert.equal(record.source_status, reject ? 3 : 0);
      if (reject) continue;
      const emitted = join(out, record.source);
      const rebuilt = run(compiler, [...options, `--output=${abc}.rebuilt.abc`, emitted]);
      assert.deepEqual(sendableEvents(rebuilt).sort(), sendableEvents(assembly).sort());
      const recovered = await load(readFileSync(emitted, 'utf8'), id + '-out');
      assert.equal(recovered.make().total, (await load(original, id + '-original')).make().total);
    }
  }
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
      for (const level of [0, 1, 2]) {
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
  // No other function reads these slots before family preparation reaches
  // the actual class or nested function occurrence.
  const sharedFunctions = ['"use shared";', 'function first() { "use sendable"; return 7; }', functions[1]];
  const sharedReaders = [
    ['shared class method', 'export class Reader { "use sendable"; read(call) { return call(first, second); } }',
      (Reader, call) => new Reader().read(call), true],
    ['shared static initialization', `export class Reader {
      "use sendable";
      static value = 7;
      static read(call) { return call(first, second); }
    }`, (Reader, call) => Reader.read(call), true],
  ];
  for (const [label, reader, invoke, shared] of [...classReaders, ...sharedReaders]) {
    const original = shared
      ? [...sharedFunctions, reader].join('\n')
      : ['import { firstValue } from "./constants.mjs";', ...functions, reader].join('\n');
    const source = join(directory, 'class-reader.ts');
    const abc = join(directory, 'class-reader.abc');
    writeFileSync(source, original);
    for (const level of [0, 1, 2]) {
      const options = ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
        '--dump-assembly', `--opt-level=${level}`];
      const assembly = run(compiler, [...options, `--output=${abc}`, source]);
      assert.ok(sendableEvents(assembly).some(event => event.includes('ldsendablevar')), label);
      const out = join(directory, `source-${fixture}`);
      run(exporter, ['d', abc, '-o', out, '--workers', '8', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} O${level} ${JSON.stringify(record)}`);
      const emitted = join(out, record.source);
      if (shared) assert.match(readFileSync(emitted, 'utf8'), /^"use shared";/m);
      const rebuilt = run(compiler, [...options, `--output=${join(directory, 'round-trip.abc')}`, emitted]);
      assert.deepEqual(sendableEvents(rebuilt).sort(), sendableEvents(assembly).sort(), label);
      assert.deepEqual(observeReader(await load(readFileSync(emitted, 'utf8'), `recovered-${fixture}`), invoke),
        observeReader(await load(original, `original-${fixture}`), invoke), label);
      ++fixture;
    }
  }
  // A method that can replace a slot invalidates the closed storage proof.
  const rewritten = join(directory, 'mutable-reader.ts');
  for (const [domain, program] of [
    ['ordinary', ['import { firstValue } from "./constants.mjs";', ...functions, classReaders[0][1]]],
    ['shared', [...sharedFunctions, sharedReaders[0][1]]],
  ]) {
    writeFileSync(rewritten, [...program, 'export function replace() { first = second; }'].join('\n'));
    for (const level of [0, 1, 2]) {
      const abc = join(directory, 'mutable-reader.abc');
      const assembly = run(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
        '--dump-assembly', `--opt-level=${level}`, `--output=${abc}`, rewritten]);
      assert.equal(sendableEvents(assembly).filter(event => event.includes('stsendablevar')).length, 3);
      const out = join(directory, `mutable-${domain}-${level}`);
      run(exporter, ['d', abc, '-o', out, '--workers', '8', '--debug-artifacts'], 3);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(entry => entry.source_status !== 2);
      assert.ok(record?.source_failure?.internal_value?.input && !record.source_complete);
    }
  }
} finally {
  rmSync(directory, { recursive: true, force: true });
}
