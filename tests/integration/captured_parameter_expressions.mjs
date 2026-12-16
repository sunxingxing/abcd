// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const cases = {
  receiver: `export class Widget {
    button(key, options = this.theme.options) { return () => [this, key, options]; }
  }`,
  receiverEntry: `export class Widget {
    button(key, options = this.theme.options) { return () => [key, options]; }
  }`,
  receiverEntryCall: `export class Widget {
    button(key, options = this.theme.options(key)) { return () => [key, options]; }
  }`,
  receiverEntryComputed: `export class Widget {
    button(key, options = this.theme[key.lookup]) { return () => [key, options]; }
  }`,
  receiverEntryWrite: `export class Widget {
    button(key, options = this.theme.options) { options += key.update; return () => [key, options]; }
  }`,
  earlier: `export function button(key, options = key.theme.options) {
    return () => [key, options];
  }`,
  trailing: `export function button(key, options = key.theme.options, tail) {
    return () => [key, options, tail];
  }`,
  module: `export const theme = {};
    export function button(key, options = theme.options) { return () => [key, options]; }
  `,
  serial: `export function button(root, state = root.state, options = state.theme.options) {
    return () => [state, options];
  }`,
  call: `export class Widget {
    button(key, options = this.theme.options(key)) { return () => [this, key, options]; }
  }`,
  newTarget: `export function Button(key, options = new.target.theme.options) {
    return () => [new.target, key, options];
  }`,
  classSelf: `export class Item {
    static first = 3;
    static second = Item.first + 1;
    static during = new Item('during', undefined, 8);
    constructor(a, b = Item.first, c = Item.second) { this.values = [a, b, c]; }
    get(a = Item.first) { return [a, this.values]; }
  }
  export function replace(value) { Item = value; }`,
};

function observeClass(mod, provided, value, fault) {
  const {Item} = mod;
  const events = [];
  const failure = Error('class initializer failed');
  const descriptors = Object.getOwnPropertyDescriptors(Item);
  mod.replace({first: -1, second: -2});
  const properties = {first: 7, second: 11};
  for (const [key, result] of Object.entries(properties)) {
    Object.defineProperty(Item, key, {configurable: true, get() {
      assert.equal(this, Item);
      events.push(key);
      if (key === fault) throw failure;
      return result;
    }});
  }
  try {
    const args = provided ? ['argument', value] : ['argument'];
    const object = new Item(...args);
    const result = provided ? object.get(value) : object.get();
    return {length: Item.length, methodLength: object.get.length, during: Item.during.values, result, events};
  } catch (error) {
    assert.equal(error, failure);
    return {threw: true, events};
  } finally {
    for (const key of Object.keys(properties)) Object.defineProperty(Item, key, descriptors[key]);
    mod.replace(Item);
  }
}

function observe(mod, name, provided, value, fault) {
  const events = [];
  const failure = new Error('default initializer failed');
  const at = (where, result) => {
    events.push(where);
    if (where === fault) throw failure;
    return result;
  };
  const constructor = mod.Button;
  const receiver = constructor ?? (mod.Widget && new mod.Widget());
  const state = {};
  const root = {
    get state() { return at('state', state); },
    get lookup() { return at('key', 'options'); },
    get update() { return at('body', 11); },
  };
  const theme = mod.theme ?? {};
  Object.defineProperty(theme, 'options', {
    configurable: true,
    get() {
      if (name !== 'call' && name !== 'receiverEntryCall') return at('options', 42);
      return at('options', function (key) {
        assert.equal(this, theme);
        assert.equal(key, root);
        return at('call', 42);
      });
    },
  });
  Object.defineProperty(receiver ?? (name === 'serial' ? state : root), 'theme', {
    configurable: true,
    get() { return at('theme', theme); },
  });
  const button = constructor ?? (receiver ? receiver.button : mod.button);
  const args = name === 'serial' ? [root, undefined] : [root];
  if (provided) {
    args.push(value);
    if (name === 'trailing') args.push('tail');
  }
  try {
    const closure = constructor ? Reflect.construct(button, args) : Reflect.apply(button, receiver, args);
    const captured = closure().map(item => item === root ? 'root' :
      item === receiver && receiver ? 'receiver' : item === state ? 'state' : item);
    return {length: button.length, captured, events};
  } catch (error) {
    assert.equal(error, failure);
    return {threw: true, events};
  }
}

function observeCallableDefault(make, args, mode) {
  const events = [];
  const callback = make();
  const other = make();
  const receiver = {audioDevice: 'wrong receiver'};
  const failure = new RangeError('default getter');
  const property = {
    get() {
      assert.equal(this, callback);
      events.push('default');
      if (mode === 'throw') throw failure;
      return receiver;
    },
  };
  if (mode === 'inherited') {
    Object.setPrototypeOf(callback, Object.create(Function.prototype, {audioDevice: property}));
  } else if (mode !== 'absent') {
    Object.defineProperty(callback, 'audioDevice', property);
  }
  assert.notEqual(callback, other);
  assert.equal(other()(), undefined);
  const result = {name: callback.name, length: callback.length, events};
  assert.throws(() => Reflect.construct(callback, [0]), TypeError);
  try {
    const captured = Reflect.apply(callback, receiver, args)();
    result.value = captured === receiver ? 'getter result' : captured;
  } catch (error) {
    assert.equal(error, failure);
    result.threw = true;
  }
  return result;
}

const scratch = mkdtempSync(join(tmpdir(), 'abcd-captured-parameter-expressions-'));
try {
  let compared = 0;
  for (const [name, source] of Object.entries(cases)) {
    const expected = await import('data:text/javascript,' + encodeURIComponent(source));
    const input = join(scratch, name + '.js');
    writeFileSync(input, source);
    const receiverEntry = name.startsWith('receiverEntry');
    for (const api of receiverEntry ? [12, 18, 24] : [18]) for (const level of [0, 1, 2]) {
      const output = join(scratch, `${name}-API${api}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--extension=ts', '--module', '--merge-abc', `--target-api-version=${api}`,
        ...(api === 12 ? ['--target-api-sub-version=beta3'] : []),
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source', '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${level} ${JSON.stringify(record?.source_failure)}`);
      const actual = await import(pathToFileURL(join(output, record.source)));
      for (const [provided, value] of [[false], [true, undefined], [true, null], [true, 0]]) {
        const classSelf = name === 'classSelf';
        const faults = classSelf ? [null, 'first', 'second']
          : receiverEntry ? [null, 'theme', 'key', 'options', 'call', 'body']
          : [null, 'state', 'theme', 'options', 'call'];
        for (const fault of faults) {
          const run = mod => classSelf ? observeClass(mod, provided, value, fault) :
            observe(mod, name, provided, value, fault);
          assert.deepEqual(run(actual), run(expected), `${name}/O${level}/${fault}`);
          ++compared;
        }
      }
    }
  }
  const derivedSource = `class Base { constructor(value) { this.value = value; } }
    export class Derived extends Base {
      constructor(value = this.angle) { super(value); }
    }`;
  const derivedInput = join(scratch, 'derived-receiver-default.js');
  writeFileSync(derivedInput, derivedSource);
  const originalDerived = await import('data:text/javascript,' + encodeURIComponent(derivedSource));
  const observeDerived = (mod, args) => {
    const {Derived} = mod;
    let reads = 0;
    Object.defineProperty(Derived.prototype, 'angle', {configurable: true, get() {
      ++reads;
      return 42;
    }});
    try {
      return {length: Derived.length, value: Reflect.construct(Derived, args).value, reads};
    } catch (error) {
      return {length: Derived.length, threw: error.name, reads};
    }
  };
  let derivedChecks = 0;
  for (const level of [0, 1, 2]) {
    const output = join(scratch, `derived-receiver-default-O${level}`);
    const abc = output + '.abc';
    execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${abc}`, derivedInput]);
    execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `derived default/O${level}: ${JSON.stringify(record?.source_failure)}`);
    const actual = await import(pathToFileURL(join(output, record.source)));
    assert.deepEqual(observeDerived(actual, []), {length: 0, threw: 'ReferenceError', reads: 0});
    for (const args of [[], [undefined], [null], [0], [17]]) {
      assert.deepEqual(observeDerived(actual, args), observeDerived(originalDerived, args),
        `derived default/O${level}/${JSON.stringify(args)}`);
      ++derivedChecks;
    }
  }
  const objectDefaults = {
    bufferedObject: 'export function take(root, input = {id: 3, kind: "fresh"}) { return () => input; }',
    orderedObject: `export function take(root,
        input = {id: 3, value: root.first, nested: {items: [], key: root.second}}) { return () => input; }`,
    serialObjects: `export function take(root = {id: 3, values: []}, other = {base: 1}, unused = undefined) {
      return () => [root, other];
    }`,
  };
  const observeObject = (mod, kind, mode) => {
    const events = [];
    const failure = Error('property getter failed');
    const root = {
      get first() {
        events.push('first');
        if (mode === 'first') throw failure;
        return 17;
      },
      get second() {
        events.push('second');
        if (mode === 'second') throw failure;
        return 23;
      },
    };
    const provided = {provided: true};
    const value = mode === 'provided' ? provided : mode === 'null' ? null : undefined;
    const args = kind === 'serialObjects'
      ? (mode === 'missing' ? [] : [value])
      : (mode === 'missing' ? [root] : [root, value]);
    try {
      const first = mod.take(...args);
      const second = mod.take(...args);
      const firstValue = first();
      const secondValue = second();
      const input = kind === 'serialObjects' ? firstValue[0] : firstValue;
      const nextInput = kind === 'serialObjects' ? secondValue[0] : secondValue;
      const list = input?.nested?.items ?? input?.values;
      if (list) {
        assert.notEqual(list, nextInput.nested?.items ?? nextInput.values);
        list.push('kept by first closure');
      }
      return {
        length: mod.take.length,
        firstValue,
        secondValue,
        keys: input == null ? [] : Object.keys(input),
        sameClosureValue: (kind === 'serialObjects' ? first()[0] : first()) === input,
        sameAcrossCalls: input === nextInput,
        sameAsProvided: input === provided,
        events,
      };
    } catch (error) {
      assert.equal(error, failure);
      return {length: mod.take.length, threw: true, events};
    }
  };
  let objectChecks = 0;
  for (const [name, source] of Object.entries(objectDefaults)) {
    const expected = await import('data:text/javascript,' + encodeURIComponent(source));
    const input = join(scratch, name + '.js');
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const output = join(scratch, name + '-O' + level);
      const abc = output + '.abc';
      execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source', '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${level}: ${JSON.stringify(record?.source_failure)}`);
      const actual = await import(pathToFileURL(join(output, record.source)));
      const modes = ['missing', 'undefined', 'null', 'provided'];
      if (name === 'orderedObject') modes.push('first', 'second');
      for (const mode of modes) {
        assert.deepEqual(observeObject(actual, name, mode), observeObject(expected, name, mode),
          `${name}/O${level}/${mode}`);
        ++objectChecks;
      }
    }
  }
  // The object buffer owns a child function. The register-only default keeps
  // its established body route, where that creation occurrence is verified.
  const methodDefault = join(scratch, 'method-default.js');
  writeFileSync(methodDefault,
    'export function take(input = {id: 3, method() { return this.id; }}) { return input; }');
  for (const level of [0, 1, 2]) {
    const output = join(scratch, 'method-default-O' + level);
    const abc = output + '.abc';
    execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=24',
      `--opt-level=${level}`, `--output=${abc}`, methodDefault]);
    execFileSync(engine, [abc, output, '--value-source', '--debug-artifacts', '--workers', '8']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `method-default/O${level}: ${JSON.stringify(record?.source_failure)}`);
    const actual = await import(pathToFileURL(join(output, record.source)));
    assert.equal(actual.take.length, 0);
    assert.equal(actual.take().method(), 3);
    assert.notEqual(actual.take().method, actual.take().method);
  }
  // These SDK arrow defaults load the callable entry, whereas the method
  // variants above load the receiver. The oracle spells the bytecode's entry
  // identity explicitly so a reconstruction using lexical/dynamic this fails.
  const callableCases = [
    ['returned-arrow', 'export function make() { return (value = this.audioDevice) => () => value; }',
      mod => mod.make, ''],
    ['instance-field', 'export class Widget { callback = (value = this.audioDevice) => () => value; }',
      mod => () => new mod.Widget().callback, 'callback'],
    ['module-cell', `export let marker = 37;
      export function make() {
        return (value = this.audioDevice) => {
          if (marker === 37) return () => value;
          return () => null;
        };
      }`, mod => mod.make, ''],
  ];
  let callableChecks = 0;
  for (const [name, source, factory, callableName] of callableCases) {
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, source);
    const expected = () => {
      const fn = {[callableName]: (value = fn.audioDevice) => () => value}[callableName];
      return fn;
    };
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const output = join(scratch, `${name}-API${api}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/API${api}/O${level}: ${JSON.stringify(record?.source_failure)}`);
      const actual = await import(pathToFileURL(join(output, record.source)));
      for (const args of [[], [undefined], [null], [0]]) {
        for (const mode of ['absent', 'own', 'inherited', 'throw']) {
          assert.deepEqual(observeCallableDefault(factory(actual), args, mode),
            observeCallableDefault(expected, args, mode), `${name}/API${api}/O${level}/${mode}`);
          ++callableChecks;
        }
      }
    }
  }
  console.log(JSON.stringify({callableChecks}));
  console.log(JSON.stringify({objectChecks}));
  console.log(JSON.stringify({derivedChecks}));
  console.log(JSON.stringify({compared}));
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
