// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
import assert from 'node:assert/strict';
import {checkGeneratedPositions} from './source_header.mjs';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(process.cwd(), 'debug-recovery-'));
const program = `export function compute(price, count) {
  const subtotal = price * count;
  const tax = subtotal + 3;
  return [subtotal, tax, price];
}
export function split(price, qty) {
  let sum;
  if (price) sum = price + 1; else sum = qty + 2;
  return [sum, sum];
}
export function captured(initial) {
  return function update(step) { initial += step; return initial; };
}
export function noarg() {
  const stamp = Math.max(4, 9);
  return [stamp, stamp];
}
export function shadow(first) {
  const value2 = first + 1;
  const value3 = value2 + 2;
  return [value2, value3, first];
}`;
function compile(name, code, debug, options = []) {
  const abc = name + '.abc';
  const output = join(root, name);
  writeFileSync(join(root, name + '.js'), code);
  execFileSync(compiler, ['--module', ...options, ...(debug ? ['--debug-info'] : []),
    '--output=' + abc, name + '.js'], {cwd: root});
  execFileSync(engine, ['d', abc, '-o', output, '--workers', '8', '--debug-artifacts'],
    {cwd: root, env: {...process.env, ABCD_CACHE_DIR: 'off'}});
  const read = file => JSON.parse(readFileSync(join(output, file), 'utf8'));
  const row = read('manifest.json').records.find(row => row.source || row.approximate_source);
  assert.ok(row);
  const file = join(output, row.source || row.approximate_source);
  return {file, text: readFileSync(file, 'utf8'), row, read};
}
try {
  for (const debug of [true, false]) {
    const {file, text, row, read} = compile(debug ? 'named' : 'stripped', program, debug);
    const mod = await import(pathToFileURL(file).href);
    assert.deepEqual(mod.compute(4, 5), [20, 23, 4]);
    assert.deepEqual(mod.split(0, 7), [9, 9]);
    assert.deepEqual(mod.split(3, 7), [4, 4]);
    const update = mod.captured(7);
    assert.deepEqual([update(2), update(4)], [9, 13]);
    assert.deepEqual(mod.noarg(), [9, 9]);
    assert.deepEqual(mod.shadow(5), [6, 8, 5]);
    if (!debug) {
      assert.doesNotMatch(text, /\b(subtotal|tax|stamp)\b/);
      continue;
    }
    for (const word of ['price','count','subtotal','tax','sum','stamp'])
      assert.ok(text.includes(word), text);
    assert.match(text, /let initialCaptured\d+ = initial;/);
    const methods = read(row.metadata).methods;
    const compute = methods.find(m => m.runtime_name === 'compute');
    assert.deepEqual(compute.debug.formals.map(f => f.name), ['price', 'count']);
    assert.ok(compute.debug.formals.every(f => f.type === 'any' && f.signature === 'any'));
    assert.ok(methods.some(m => m.annotations.some(a => a.descriptor && a.elements &&
      a.members.length === a.elements && a.members.every(e => e.name && Number.isInteger(e.bits)))));
    const spans = read(row.method_positions).positions.filter(s => s.method === compute.entity);
    assert.ok(spans.some(s => s.original?.line === 1 && s.original.column > 0));
    checkGeneratedPositions(text, spans);
    for (const span of spans) {
      const event = compute.debug.scopes.positions.filter(p => p.pc <= span.pc).at(-1);
      if (event?.line == null) assert.equal(span.original, undefined);
      else assert.deepEqual([span.original.method, span.original.line, span.original.column],
        [compute.entity, event.line, event.column]);
    }
  }
  // The captured constructor survives reassignment of the exported binding.
  // Exercise both an initializer and a direct declaration, including a
  // descendant closure and names already taken by a field and module binding.
  for (const [name, fields, opt] of [
    ['plain', '', 0],
    ['initialized', 'static current;', 0],
    ['optimized', 'static current;', 2],
    ['collision', 'static RegistryRef = 11; static current;', 2],
  ]) {
    const conflict = name === 'collision';
    const {file, text} = compile(name, `
      ${conflict ? 'export const RegistryClass = 9;' : ''}
      export class Registry {
        ${fields}
        static open() {
          if (!Registry.current) Registry.current = new Registry();
          return Registry.current;
        }
        read() { return () => Registry.current; }
      }
      export function reset() { Registry = null; }
    `, false, [`--opt-level=${opt}`]);
    const mod = await import(pathToFileURL(file).href);
    const original = mod.Registry;
    const item = original.open();
    const read = item.read();
    mod.reset();
    assert.equal(mod.Registry, null);
    assert.equal(original.open(), item);
    assert.equal(read(), item);
    assert.equal(original.name, 'Registry');
    assert.match(text, /new RegistryRef\d*\(\)/);
    assert.doesNotMatch(text, /(?:local|value)\d+\.current/);
    if (conflict) {
      assert.equal(mod.RegistryClass, 9);
      assert.equal(original.RegistryRef, 11);
      assert.match(text, /new RegistryRef\d+\(\)/);
      assert.match(text, /const RegistryClass\d+ = class Registry/);
    }
  }
  // A mutable captured binding is not a stable reference to the class.
  {
    const {file, text} = compile('writable', `
      export function make() {
        let active = class Worker {};
        return [() => active, next => { active = next; }];
      }
    `, false);
    const [read, write] = (await import(pathToFileURL(file).href)).make();
    assert.equal(read().name, 'Worker');
    write(null);
    assert.equal(read(), null);
    assert.doesNotMatch(text, /\bWorkerRef\d*\b/);
  }
  const spec = '@normalized:N&&&@scope/demo/lib&1.2';
  const {read, row} = compile('requests', 'import {thing} from "' + spec +
    '"; import {other} from "./peer.js"; export const result = [thing, other];', true);
  const dependency = read('dependencies.json').records.find(r => r.entity === row.entity);
  assert.equal(dependency.bundle_descriptor_required, true);
  const requests = dependency.requests;
  assert.deepEqual(requests.find(r => r.raw === spec), {raw: spec, path:'@scope/demo/lib', package:'@scope/demo', version:'1.2'});
  assert.deepEqual(requests.find(r => r.raw === './peer.js'), {raw:'./peer.js'});
} finally {
  rmSync(root, {recursive:true, force:true});
}
