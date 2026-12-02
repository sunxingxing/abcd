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

const scratch = mkdtempSync(join(tmpdir(), 'abcd-captured-parameter-expressions-'));
try {
  let compared = 0;
  for (const [name, source] of Object.entries(cases)) {
    const expected = await import('data:text/javascript,' + encodeURIComponent(source));
    const input = join(scratch, name + '.js');
    writeFileSync(input, source);
    const receiverEntry = name.startsWith('receiverEntry');
    for (const api of receiverEntry ? [12, 18, 24] : [18]) for (const level of [0, 2]) {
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
  for (const level of [0, 2]) {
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
  console.log(JSON.stringify({derivedChecks}));
  console.log(JSON.stringify({compared}));
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
