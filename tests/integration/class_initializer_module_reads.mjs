// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [engine, compiler, disassembler] = process.argv.slice(2);
const bindings = 'export enum Switch { OFF = "off", ON = "on" }';
const fields = 'static list = [Switch.OFF, Switch.ON];';
const configs = `export class Config { ${fields} }
  export class Instance { list = [Switch.ON, Switch.OFF]; }
  export function read() { return [Switch.OFF, Switch.ON]; }`;
const variants = {
  ordinary: `${bindings}\n${configs}`,
  protected: `${bindings}\nexport let Config;
    try { Config = class { ${fields} }; } catch (error) { throw error; }`,
  catchBody: `${bindings}\nexport function guard(run) {
    try { run(); } catch (error) { return class { ${fields} }; }
  }`,
  family: `${bindings}\nexport class Config { ${fields} static read = () => [Switch.OFF, Switch.ON]; }`,
  self: `${bindings}\nexport class Config { ${fields} static self() { return Config; } }`,
  hoistedUndefined: `export class Config { ${fields} }\n${bindings}`,
  iterator: `${bindings}
    export function run(base, values, initialize, record) {
      class Holder extends base {
        static initial = initialize(() => Holder);
        self() { return Holder; }
      }
      for (const value of values) { record(value); }
      try { record("after"); } catch (error) { record("caught", error); }
      return [Holder.initial, new Holder().self() === Holder];
    }`,
};

function load(source) {
  return import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'));
}

function observe(module, failure) {
  const events = [];
  const sentinel = new Error('enum getter');
  for (const key of ['OFF', 'ON'])
    Object.defineProperty(module.Switch, key, {get() {
      events.push(key);
      if (key === failure) throw sentinel;
      return key.toLowerCase() + '-updated';
    }});
  try {
    const {Config, Instance, read, guard} = module;
    const descriptor = Config && Object.getOwnPropertyDescriptor(Config, 'list');
    const skipped = guard?.(() => {});
    const captured = guard?.(() => { throw sentinel; });
    const values = [descriptor, skipped, captured?.list, Config?.self?.() === Config,
      Instance && new Instance().list, read?.(), Config?.read?.()];
    return {events, values};
  } catch (error) {
    assert.equal(error, sentinel);
    return {events, threw: true};
  }
}

function observeIterator({run}, fault) {
  const events = [];
  const error = new Error('original');
  const closeError = new Error('close');
  let next = 0;
  const values = {
    [Symbol.iterator]() {
      events.push('iterator');
      if (fault === 'iterator') throw error;
      return {
        next() {
          events.push('next');
          if (fault === 'next') throw error;
          return {done: fault === 'empty' || next === 2, value: ++next};
        },
        get return() {
          events.push('return getter');
          if (fault === 'close getter') throw closeError;
          return function() {
            events.push('return call');
            if (fault === 'close call') throw closeError;
            return {done: true};
          };
        },
      };
    },
  };
  const initialize = readClass => {
    events.push('initialize');
    if (fault === 'initialize') throw error;
    return typeof readClass();
  };
  const record = (value, caught) => {
    events.push(caught ? [value, caught === error] : value);
    if ((value === 1 && ['body', 'close getter', 'close call'].includes(fault)) ||
        (value === 'after' && fault === 'after')) throw error;
  };
  try {
    const base = fault === 'heritage' ? {} : class {};
    return {events, value: run(base, values, initialize, record)};
  } catch (thrown) {
    return {events, thrown: thrown === error ? 'original' : thrown === closeError ? 'close' : thrown.name};
  }
}

const sendableClass = 'class Cell { constructor() { "use sendable"; } }';
const asyncCell = 'async () => { try { return new Cell(); } catch (error) { return null; } }';
const classReads = {
  direct: ['static type = Cell; static echo(Cell) { return Cell; }', ({Consumer}) => {
    const marker = {};
    assert.equal(Consumer.echo(marker), marker);
    return new Consumer.type();
  }],
  distinct: ['static types = [Cell, Other, Cell]; static instance = new Other();', ({Consumer}) => {
    const [first, other, last] = Consumer.types;
    assert.equal(first, last);
    assert.notEqual(first, other);
    assert.equal(Consumer.instance.constructor, other);
    return new first();
  }, 'class Other { constructor() { "use sendable"; } }'],
  nested: ['static make = () => new Cell();', module => module.Consumer.make()],
  asyncNested: [`static make = ${asyncCell};`, module => module.Consumer.make()],
  instance: [`make = ${asyncCell};`, module => new module.Consumer().make()],
  member: ['make() { return new Cell(); }', module => new module.Consumer().make()],
  hoisted: [`static make = ${asyncCell};`, module => module.Consumer.make(),
    'export const readClass = () => Cell;'],
};

async function observeSendable(module, construct) {
  const {Consumer, readClass} = module;
  assert.equal(Consumer.self, Consumer);
  const first = await construct(module), second = await construct(module);
  assert.notEqual(first, second);
  assert.equal(first.constructor, second.constructor);
  if (readClass) assert.equal(first.constructor, readClass());
  return {name: first.constructor.name, ownKeys: Reflect.ownKeys(first)};
}

const scratch = mkdtempSync(join(tmpdir(), 'abcd-class-module-reads-'));
function savedClassExports(abc, assembly, level) {
  execFileSync(disassembler, ['--verbose', abc, assembly]);
  const entry = readFileSync(assembly, 'utf8').split('\n.function ').find(text =>
    text.slice(0, text.indexOf('\n')).includes('.func_main_0('));
  assert.ok(entry);
  const creation = entry.match(/\tcallruntime\.definesendableclass[^\n]*\n/);
  const save = entry.match(/\tcallruntime\.stsendablevar 0x0, 0x0\s+# offset: 0x([\da-f]+)/);
  const load = entry.match(/\tcallruntime\.ldsendablevar 0x0, 0x0\s+# offset: 0x([\da-f]+)/);
  const exported = entry.match(/\tstmodulevar 0x0\s+# offset: 0x([\da-f]+)/);
  assert.ok(creation && save && load && exported);
  assert.ok(creation.index < save.index && save.index < load.index && load.index < exported.index);
  const start = parseInt(load[1], 16);
  const end = parseInt(exported[1], 16);
  // Pinned dynamic ISA in isa.yaml. Replace the already-initialized slot
  // read with its saved class result and keep offsets and debug ranges valid.
  // In the optimized lowering the slot write leaves the class in the accumulator.
  const lda = 0x60, sta = 0x61, nop = 0xd5, ldundefined = 0x00;
  const registerWrites = [...entry.slice(creation.index + creation[0].length, save.index).matchAll(/\tsta v(\d+)\s+#/g)];
  const guardedWrite = entry.slice(load.index, exported.index).match(/\tsta v(\d+)\s+#/);
  const variants = level === 0
    ? registerWrites.map(([, register]) => [`register-${register}`, [lda, Number(register)]])
    : [['accumulator', [sta, Number(guardedWrite?.[1]), lda, Number(guardedWrite?.[1])]]];
  assert.ok(variants.length >= (level === 0 ? 2 : 1));
  const original = readFileSync(abc);
  return [...variants, ['different-export', [ldundefined]]].map(([name, replacement]) => {
    assert.ok(replacement.every(byte => Number.isInteger(byte) && byte >= 0 && byte <= 255));
    assert.ok(end - start >= replacement.length);
    const bytes = Buffer.from(original);
    bytes.fill(nop, start, end);
    bytes.set(replacement, start);
    const checksumOffset = 8, versionOffset = 12, modulus = 65521;
    let low = 1, high = 0;
    for (const byte of bytes.subarray(versionOffset)) {
      low = (low + byte) % modulus;
      high = (high + low) % modulus;
    }
    bytes.writeUInt32LE(high * 65536 + low, checksumOffset);
    return [name, bytes];
  });
}

function observeClassExport(module) {
  let read;
  new module.Reader(callback => { read = callback; });
  const cls = read();
  return [cls.name, new cls() instanceof cls, module.default?.name, cls === module.default];
}
let cases = 0;
try {
  for (const [name, source] of Object.entries(variants)) {
    const input = join(scratch, `${name}.ts`);
    writeFileSync(input, source);
    // es2abc emits live enum property reads here. Preserve the hoisted
    // undefined slot and runtime enum assignments in the JS oracle.
    const reference = source.replace(bindings, `export var Switch;
      (function(value) { value.OFF = "off"; value.ON = "on"; })(Switch || (Switch = {}));`);
    for (const level of [0, 1, 2]) {
      const out = join(scratch, `${name}-O${level}`);
      const abc = `${out}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--value-source', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(row => row.source_status !== 2);
      assert.equal(record.source_complete, true, `${name}/O${level}: ${JSON.stringify(record)}`);
      const emitted = readFileSync(join(out, record.source), 'utf8');
      if (name === 'hoistedUndefined') {
        await assert.rejects(load(reference), TypeError);
        await assert.rejects(load(emitted), TypeError);
        cases++;
        continue;
      }
      if (name === 'iterator') {
        const actual = await load(emitted);
        const expected = await load(reference);
        for (const fault of ['none', 'empty', 'heritage', 'initialize', 'iterator', 'next',
          'body', 'close getter', 'close call', 'after']) {
          assert.deepEqual(observeIterator(actual, fault), observeIterator(expected, fault), `O${level}/${fault}`);
          cases++;
        }
        continue;
      }
      for (const failure of [undefined, 'OFF', 'ON']) {
        const nonce = `\n// ${name}/O${level}/${failure}`;
        assert.deepEqual(observe(await load(emitted + nonce), failure),
          observe(await load(reference + nonce), failure), nonce);
        cases++;
      }
    }
  }
  for (const [name, [member, construct, prefix = '']] of Object.entries(classReads)) {
    const source = `${sendableClass}
      ${prefix}
      export class Consumer { static self = Consumer; ${member} }
    `;
    const expected = await load(source);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const out = join(scratch, `sendable-${name}-API${api}-O${level}`);
      const compile = (file, abc) => execFileSync(compiler,
        ['--module', '--merge-abc', '--extension=ts', `--target-api-version=${api}`,
          `--opt-level=${level}`, `--output=${abc}`, file]);
      const read = (abc, output) => {
        execFileSync(engine, [abc, output, '--value-source', '--workers', '8']);
        const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
        return manifest.records.find(row => row.source_status !== 2);
      };
      const input = out + '.ts', abc = out + '.abc';
      writeFileSync(input, source);
      compile(input, abc);
      const record = read(abc, out);
      assert.equal(record?.source_complete, true, `${name}/O${level} ${JSON.stringify(record)}`);
      const text = readFileSync(join(out, record.source), 'utf8');
      assert.match(text, /"use sendable";/);
      const emitted = out + '-emitted.ts';
      writeFileSync(emitted, text);
      compile(emitted, out + '-emitted.abc');
      const actual = await load(text);
      assert.deepEqual(await observeSendable(actual, construct), await observeSendable(expected, construct));
      ++cases;
      if (name === 'direct') {
        const late = `export class Early { static self = Early; static type = Cell; } ${sendableClass}`;
        await assert.rejects(load(late), ReferenceError);
        writeFileSync(input, late);
        compile(input, abc);
        const output = out + '-late';
        const early = read(abc, output);
        assert.equal(early?.source_complete, true);
        await assert.rejects(load(readFileSync(join(output, early.source), 'utf8')), ReferenceError);
        ++cases;
      }
      if (!['asyncNested', 'direct'].includes(name) || api !== 18) continue;
      const rewritten = source + 'export function rewrite(value) { Cell = value; }';
      writeFileSync(input, rewritten);
      compile(input, abc);
      const refusal = read(abc, out + '-rewritten');
      assert.equal(refusal?.source_status, 3, JSON.stringify(refusal));
      assert.ok(refusal.source_failure?.causes.some(cause =>
        cause.domain === 'abcd::analysis::InternalValueInput'), JSON.stringify(refusal));
    }
  }
  // A named static self-read can use a private slot before publication.
  // Both consumers must subsequently see the same initialized constructor.
  for (const receiver of ['Cell', 'this']) for (const level of [0, 1, 2]) {
    const out = join(scratch, `static-receiver-${receiver}-O${level}`);
    const source = `class Cell {
      constructor() { "use sendable"; }
      static seed: number = 5;
      static total: number = ${receiver}.seed + ${receiver}.seed;
    }
    export class Reader { static self = Reader; static cell = Cell; }
    export function read() { return Cell; }`;
    const compile = (file, output) => execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts',
      '--target-api-version=18', `--opt-level=${level}`, `--output=${output}`, file]);
    writeFileSync(out + '.ts', source);
    compile(out + '.ts', out + '.abc');
    execFileSync(engine, [out + '.abc', out, '--value-source', '--workers', '8']);
    const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
    const record = manifest.records.find(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, `${receiver}/O${level} ${JSON.stringify(record)}`);
    const recovered = join(out, record.source);
    compile(recovered, out + '-recompiled.abc');
    for (const text of [source, readFileSync(recovered, 'utf8')]) {
      const {Reader, read} = await load(text.replaceAll(': number', ''));
      assert.equal(Reader.cell, read());
      assert.equal(read().total, 10);
    }
    ++cases;
  }
  const classExport = `${sendableClass}
    export default Cell;
    export class Reader {
      constructor(publish) { "use sendable"; publish(() => Cell); }
    }`;
  for (const level of [0, 1, 2]) {
    const stem = join(scratch, `saved-class-O${level}`);
    const input = stem + '.ts', abc = stem + '.abc';
    const compile = (file, output) => execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts',
      '--target-api-version=18', `--opt-level=${level}`, `--output=${output}`, file]);
    writeFileSync(input, classExport);
    compile(input, abc);
    for (const [name, bytes] of savedClassExports(abc, stem + '.pa', level)) {
      const out = `${stem}-${name}`;
      writeFileSync(out + '.abc', bytes);
      execFileSync(engine, [out + '.abc', out, '--value-source', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, `${name}/O${level} ${JSON.stringify(record)}`);
      const recovered = join(out, record.source);
      const text = readFileSync(recovered, 'utf8');
      const sameClass = name !== 'different-export';
      const expected = sameClass ? classExport : classExport.replace('export default Cell;', 'export default undefined;');
      assert.deepEqual(observeClassExport(await load(text)), observeClassExport(await load(expected)));
      compile(recovered, out + '-recompiled.abc');
      ++cases;
    }
  }
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
console.log(`${cases} O0/O2 class initializer module behavior comparisons`);
