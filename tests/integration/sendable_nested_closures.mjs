// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';

const [exporter, compiler] = process.argv.slice(2);
const dir = mkdtempSync(join(tmpdir(), 'abcd-sendable-closure-'));
function run(command, args, allowed = [0]) {
  const result = spawnSync(command, args, { encoding: 'utf8', timeout: 30000 });
  assert.ifError(result.error);
  assert.ok(allowed.includes(result.status), result.stdout + result.stderr);
}
function compile(file, abc, level) {
  run(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
    `--opt-level=${level}`, `--output=${abc}`, file]);
}
function decompile(abc, out) {
  run(exporter, ['d', abc, '-o', out, '--workers', '8', '--debug-artifacts'], [0, 3]);
  const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
  const [record] = manifest.records.filter(item => item.source_status !== 2);
  assert.ok(record);
  return record.source_complete ? { file: join(out, record.source), record } : { record };
}
function readSource({ file, record }) {
  assert.ok(file, JSON.stringify(record));
  assert.equal(record.source_language, 'arkts');
  const text = readFileSync(file, 'utf8');
  assert.match(text, /"use sendable";/);
  return text;
}
function load(source, label) {
  const file = join(dir, label + '.mjs');
  writeFileSync(file, source);
  return import(pathToFileURL(file));
}
const cases = [
  ['realm', 'export function make() { "use sendable"; return globalThis; }',
    make => make() === globalThis],
  ['realm-call', 'export function make(key) { "use sendable"; return globalThis[key].abs(-7); }',
    make => make('Math')],
  ['capture', 'export function make(value) { "use sendable"; return () => value + 1; }',
    make => [make(4)(), make(8)()]],
  ['closed', 'export function make() { "use sendable"; return () => 2; }',
    make => make()()],
  ['class', 'export function make(value) { "use sendable"; return class Local { read() { return value; } }; }',
    make => {
      const Local = make(7);
      return [Local.name, new Local().read()];
    }],
  ['argument', 'export function make(value) { "use sendable"; const call = x => x(); return call(() => value); }',
    make => make(12)],
  ['member', `export function make(owner, value) {
    "use sendable";
    const add = () => value + 1;
    const subtract = () => value - 1;
    return owner.run(add, subtract);
  }`, make => {
    const calls = [];
    const owner = { get run() {
      calls.push('lookup');
      return function (add, subtract) {
        assert.equal(this, owner);
        calls.push('call');
        return [add, subtract];
      };
    } };
    const [add, subtract] = make(owner, 15);
    return [calls, add(), subtract()];
  }],
  ['import', `import { invoke } from "./callbacks.mjs";
    export function make(value) { "use sendable"; return invoke(() => value + 1, () => value - 1); }
  `, make => make(20)],
];
try {
  writeFileSync(join(dir, 'callbacks.mjs'), 'export function invoke(add, subtract) { return [add(), subtract()]; }');
  for (const [kind, code, observe] of cases) for (const level of [0, 1, 2]) {
    const label = `${kind}-O${level}`;
    const source = join(dir, label + '.ts');
    const abc = join(dir, label + '.abc');
    writeFileSync(source, code);
    compile(source, abc, level);
    const output = decompile(abc, join(dir, label + '-source'));
    const recovered = await load(readSource(output), label + '-recovered');
    const original = await load(code, label + '-original');
    assert.equal(recovered.make.name, original.make.name);
    assert.equal(recovered.make.length, original.make.length);
    assert.deepEqual(observe(recovered.make), observe(original.make));
    const rebuilt = join(dir, label + '-rebuilt.abc');
    compile(output.file, rebuilt, level);
    readSource(decompile(rebuilt, join(dir, label + '-rebuilt-source')));
  }
  // A Sendable function can write an initialized ESM local. A lexical
  // capture has no such slot, even when its spelling is identical.
  for (const level of [0, 1, 2]) {
    for (const [kind, body] of [
      ['direct', 'current = value; return value;'],
      ['readback', 'current = value; return current;'],
      ['conditional', 'if (value) current = value; return current;'],
    ]) {
      const label = `store-${kind}-O${level}`;
      const source = join(dir, label + '.ts');
      const abc = join(dir, label + '.abc');
      const code = `export let current = 1;
        export function set(value) { "use sendable"; ${body} }
        export function read() { return current; }`;
      writeFileSync(source, code);
      compile(source, abc, level);
      const output = decompile(abc, join(dir, label + '-source'));
      const text = readSource(output);
      const rebuilt = join(dir, label + '-rebuilt.abc');
      compile(output.file, rebuilt, level);
      const again = readSource(decompile(rebuilt, join(dir, label + '-rebuilt-source')));
      const observe = mod => [mod.current, mod.set(7), mod.read(), mod.set(0), mod.current, mod.read()];
      const expected = observe(await load(code, label + '-original'));
      assert.deepEqual(observe(await load(text, label + '-recovered')), expected);
      assert.deepEqual(observe(await load(again, label + '-roundtrip')), expected);
    }
    const local = join(dir, 'lexical.ts');
    const abc = join(dir, `lexical-O${level}.abc`);
    writeFileSync(local, `let current = 1;
      export function set(value) { "use sendable"; current = value; }
      export function read() { return current; }`);
    compile(local, abc, level);
    const rejected = decompile(abc, join(dir, `lexical-O${level}-source`));
    assert.ok(rejected.record.source_failure?.capture, JSON.stringify(rejected.record));
  }
  // A native self name would capture the realm identifier here.
  const collision = join(dir, 'realm-shadow.ts');
  writeFileSync(collision, `export function factory() {
    return {globalThis: function() { "use sendable"; return globalThis; }}.globalThis;
  }`);
  for (const level of [0, 1, 2]) {
    const abc = join(dir, `realm-shadow-O${level}.abc`);
    compile(collision, abc, level);
    const result = decompile(abc, join(dir, `realm-shadow-O${level}-source`));
    if (result.file) {
      const {factory} = await load(readSource(result), `realm-shadow-O${level}-recovered`);
      const fn = factory();
      assert.equal(fn.name, 'globalThis');
      assert.equal(fn(), globalThis);
    } else assert.ok(result.record.source_printing, JSON.stringify(result.record));
  }
  // Property-name inference does not introduce a lexical self name. In this
  // case the nested arrow must continue to refer to the global worker.
  const shadow = `export function factory() {
    return { worker: function() { "use sendable"; return () => worker; } }.worker;
  }`;
  const file = join(dir, 'shadow.ts');
  writeFileSync(file, shadow);
  for (const level of [0, 1, 2]) {
    const abc = join(dir, `shadow-O${level}.abc`);
    compile(file, abc, level);
    const result = decompile(abc, join(dir, `shadow-O${level}-source`));
    if (result.file) {
      const { factory } = await load(readSource(result), `shadow-O${level}-recovered`);
      const marker = {};
      globalThis.worker = marker;
      try {
        const worker = factory();
        assert.equal(worker.name, 'worker');
        assert.equal(worker()(), marker);
      } finally { delete globalThis.worker; }
    } else assert.ok(result.record.source_printing, JSON.stringify(result.record));
  }
} finally { rmSync(dir, { recursive: true, force: true }); }
