// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-static-closure-'));
const run = (program, args) => {
  const result = spawnSync(program, args, {encoding: 'utf8', timeout: 30000});
  assert.ifError(result.error);
  assert.equal(result.status, 0, result.stderr || result.stdout);
  return result.stdout;
};
const config = `
export class Config {
  static choice = read('choice');
  static convert = (value) => value === 'y' || value === 'yes';
  static check() { return Config.convert(Config.choice); }
}`;
const before = `
export class Before {
  static number = 41;
  static get() { return Before.number; }
}`;
const after = `
export class After {
  static number = 43;
  static get() { return After.number; }
}`;

try {
  writeFileSync(join(directory, 'dependency.mjs'), `
export const trace = [];
export function read(key) { trace.push(key); return 'yes'; }
`);
  const harness = join(directory, 'harness.mjs');
  writeFileSync(harness, `
import { trace } from './dependency.mjs';
const {Config, Before, After} = await import(process.argv[2]);
const descriptor = Object.getOwnPropertyDescriptor(Config, 'convert');
console.log(JSON.stringify({
  trace, state: [Config.choice, Config.check.call(null), Config.convert('n')],
  descriptor: [descriptor.value.name, descriptor.value.length,
               descriptor.enumerable, descriptor.configurable, descriptor.writable],
  siblingValues: [Before?.get(), After?.get()],
}));
`);
  for (const [name, members] of [['single', config], ['siblings', before + config + after]]) {
    const source = `import { read } from './dependency.mjs';\n${members}`;
    const input = join(directory, `${name}.ts`);
    const original = join(directory, `${name}.mjs`);
    writeFileSync(input, source);
    writeFileSync(original, source);
    const expected = run(process.execPath, [harness, original]);
    for (const optimize of ['default', 'O0', 'O1']) {
      const stem = `${name}-${optimize}`;
      const abc = join(directory, `${stem}.abc`);
      const output = join(directory, stem);
      const flags = optimize === 'default' ? [] : [`--opt-level=${optimize.slice(1)}`];
      run(compiler, ['--module', '--merge-abc', '--extension=ts', '--record-name=static_closure',
        ...flags, `--output=${abc}`, input]);
      run(structure, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = manifest.records.find(r => r.planned_source === 'sources/static_closure.mjs');
      assert.ok(row?.source_complete && row.method_positions && row.entry_positions, JSON.stringify(row));
      const recovered = readFileSync(join(output, row.source), 'utf8');
      const entry = JSON.parse(readFileSync(join(output, row.entry_positions))).positions;
      const methods = JSON.parse(readFileSync(join(output, row.method_positions))).positions;
      const bytes = Buffer.from(recovered);
      assert.ok(entry.length && methods.length, stem);
      for (const {begin, end} of [...entry, ...methods]) {
        assert.ok(begin[0] >= bytes.indexOf('\n') + 1 && begin[0] <= end[0] && end[0] <= bytes.length, stem);
        for (const [offset, line, column] of [begin, end]) {
          const lines = bytes.subarray(0, offset).toString().split('\n');
          assert.equal(line, lines.length, stem);
          assert.equal(column, Buffer.byteLength(lines.at(-1)), stem);
        }
      }
      const located = text => methods.find(({begin, end}) => bytes.subarray(begin[0], end[0]).toString() === text);
      const initializer = located('"choice"');
      const closure = located('"yes"');
      assert.ok(initializer && closure && initializer.method !== closure.method, stem);
      const emitted = join(directory, `${stem}.mjs`);
      writeFileSync(emitted, recovered);
      assert.equal(run(process.execPath, [harness, emitted]), expected, stem);
    }
  }
  // Branch elimination removes the child's receiver read, but the class
  // initializer can retain the lexical save used by the field's own base.
  const withoutCapture = '(value) => { if (false) return this; return value === 7; }';
  const fixtures = [
    ['unusedReceiver', withoutCapture],
    ['effectfulValue', `retain(${withoutCapture})`],
  ];
  const receiverOracle = join(directory, 'receiver-oracle.mjs');
  writeFileSync(receiverOracle, `
import assert from 'node:assert/strict';
const events = [];
globalThis.retain = value => {
  events.push(value(7), value(8));
  if (process.argv[3] === 'throw') throw new Error('initialization failed');
  return value;
};
let result;
try {
  const {Config} = await import(process.argv[2]);
  const property = Object.getOwnPropertyDescriptor(Config, 'convert');
  assert.equal(typeof property.value, 'function');
  result = {
    calls: [Config.convert(7), Config.convert.call({}, 8)],
    descriptor: [property.value.name, property.value.length, property.enumerable,
      property.configurable, property.writable],
  };
} catch (error) {
  result = {error: error.message};
}
console.log(JSON.stringify({events, result}));
`);
  for (const [name, expression] of fixtures) {
    const source = `export class Config { static convert = ${expression}; }`;
    const input = join(directory, `${name}.ts`);
    const original = join(directory, `${name}.mjs`);
    writeFileSync(input, source);
    writeFileSync(original, source);
    for (const optimization of [1, 2]) for (const api of [12, 18]) {
      const stem = `${name}-API${api}`;
      const abc = join(directory, `${stem}.abc`);
      const output = join(directory, stem + '-O' + optimization);
      run(compiler, ['--module', '--merge-abc', '--extension=ts', `--record-name=${name}`,
        `--target-api-version=${api}`, `--opt-level=${optimization}`, '--branch-elimination', `--output=${abc}`, input]);
      run(structure, [abc, output, '--value-source']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.planned_source === `sources/${name}.mjs`);
      assert.ok(row?.source_complete, JSON.stringify(row));
      const emitted = join(output, row.source);
      assert.match(readFileSync(emitted, 'utf8'), /static convert = /);
      for (const fault of ['ok', 'throw']) {
        assert.equal(run(process.execPath, [receiverOracle, pathToFileURL(emitted).href, fault]),
          run(process.execPath, [receiverOracle, pathToFileURL(original).href, fault]), `${stem}/${fault}`);
      }
    }
  }
  const detached = {};
  const receiverCases = [
    ['direct', 'static convert = () => this;', Config => {
      assert.equal(Config.convert.call(detached), Config);
    }],
    ['multiple', 'static first = this; static convert = () => () => this; static last = this;', Config => {
      assert.equal(Config.first, Config);
      assert.equal(Config.convert.call(detached)(), Config);
      assert.equal(Config.last, Config);
    }],
    ['asyncCapture', 'static convert = async () => { await 0; return () => this; };', async Config => {
      assert.equal((await Config.convert.call(detached))(), Config);
    }],
    ['defaults', `
      static wait = 8;
      static convert = (fn, wait = Config.wait) => {
        const callback = () => fn();
        return [this, callback, wait, Config.wait];
      };
    `, Config => {
      assert.equal(Config.convert.length, 1);
      for (const [given, expected] of [[undefined, 8], [0, 0], [null, null]]) {
        const [receiver, callback, wait, ownWait] = Config.convert.call(detached, () => detached, given);
        assert.equal(receiver, Config);
        assert.equal(callback(), detached);
        assert.equal(wait, expected);
        assert.equal(ownWait, 8);
      }
    }],
    ['differentReceiver', 'static convert = () => ({ method() { return this; }, arrow: () => this });', Config => {
      const {method, arrow} = Config.convert();
      assert.equal(method.call(detached), detached);
      assert.equal(arrow.call(detached), Config);
    }],
    ['mutableCell', `
      static convert = (() => {
        let saved = this;
        return [() => saved, (value) => { saved = value; }];
      })();
    `, Config => {
      const [read, write] = Config.convert;
      assert.equal(read(), Config);
      write(detached);
      assert.equal(read(), detached);
    }],
    ['classBoundary', `
      static convert = () => {
        class Inner { static captured = () => this; }
        return [this, Inner];
      };
    `, Config => {
      const [outer, Inner] = Config.convert.call(detached);
      assert.equal(outer, Config);
      assert.equal(Inner.captured.call(detached), Inner);
    }],
  ];
  for (const [name, elements, check] of receiverCases) {
    const source = join(directory, `${name}.js`);
    writeFileSync(source, `export class Config { ${elements} }\n`);
    for (const [api, level] of [[18, 0], [18, 2], [24, 0], [24, 2]]) {
      const output = join(directory, `${name}-API${api}-O${level}`);
      const abc = output + '.abc';
      run(compiler, ['--module', '--merge-abc', '--extension=js', '--record-name=liveReceiver',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, source]);
      run(structure, [abc, output, '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.planned_source === 'sources/liveReceiver.mjs');
      assert.ok(row?.source_complete, JSON.stringify(row));
      const {Config} = await import(pathToFileURL(join(output, row.source)));
      assert.ok(Config);
      await check(Config);
    }
  }
  const preludeOracle = join(directory, 'prelude-oracle.mjs');
  writeFileSync(preludeOracle, `
const mode = process.argv[3];
const fault = {};
const events = [];
let receiver;
const trace = (name, ...rest) => {
  events.push([name, ...rest]);
  if (name === mode) throw fault;
};
globalThis.theme = mode === 'null' ? null : {get palette() {
  trace('palette');
  return {get accent() { trace('accent'); return 'blue'; }};
}};
globalThis.style = {get display() {
  trace('display');
  return {get height() { trace('height'); return 7; }};
}};
globalThis.parent = mode === 'null' ? undefined : {get first() {
  trace('first');
  return {get second() { trace('second'); return {third: 9}; }};
}};
globalThis.combine = (a, b) => { trace('combine', a, b); return [a, b]; };
globalThis.fallback = cls => { receiver = cls; trace('fallback'); return {value: 11}; };
globalThis.mark = (cls, label = 'after') => { receiver = cls; trace(label, cls.value); return 13; };
let result;
try {
  const {Example} = await import(process.argv[2]);
  const value = Object.getOwnPropertyDescriptor(Example, 'value');
  result = {value, keys: Object.keys(Example), receiver: receiver ? receiver === Example : null};
} catch (error) {
  if (error !== fault) throw error;
  result = 'fault';
}
console.log(JSON.stringify({events, result}));
`);
  for (const [name, fields, faults] of [
    ['paired', `
      static value = globalThis.combine(globalThis.theme?.palette?.accent, globalThis.style?.display?.height);
      static after = globalThis.mark(this);
    `, ['normal', 'null', 'palette', 'accent', 'display', 'height', 'combine', 'after']],
    ['nullish', `
      static value = globalThis.parent?.first?.second?.third ?? globalThis.fallback(this)?.value;
    `, ['normal', 'null', 'first', 'second']],
    ['fallback', `
      static value = globalThis.parent?.first?.second?.missing ?? globalThis.fallback(this)?.value;
    `, ['normal', 'null', 'first', 'second', 'fallback']],
    ['precedingField', `
      static before = globalThis.mark(this, 'before');
      static value = globalThis.theme?.palette?.accent ?? globalThis.fallback(this);
      static after = globalThis.mark(this);
    `, ['normal', 'null', 'before', 'palette', 'accent', 'after']],
  ]) {
    const original = join(directory, `prelude-${name}.mjs`);
    writeFileSync(original, `export class Example { ${fields} }`);
    for (const level of [0, 1, 2]) {
      const out = join(directory, `prelude-${name}-O${level}`);
      const abc = out + '.abc';
      run(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, original]);
      run(structure, [abc, out, '--workers', '8', '--debug-artifacts']);
      const row = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.find(r => r.source_status !== 2);
      assert.ok(row?.source_complete, JSON.stringify(row));
      const recovered = join(out, row.source);
      assert.match(readFileSync(recovered, 'utf8'), /static value = \(\(\) => \{/);
      for (const fault of faults) {
        assert.equal(run(process.execPath, [preludeOracle, recovered, fault]),
          run(process.execPath, [preludeOracle, original, fault]), `${name}/O${level}/${fault}`);
      }
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
