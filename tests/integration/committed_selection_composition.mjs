// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const predicate = `
  const value = target.read(arg, target.key);
  if (check.empty(value) || !value?.includes(target.needle)) return false;`;
const iteration = `
  for (const item of value.split('|')) if (check.equal(target.needle, item)) return true;
  return false;`;
const variants = {
  closure: `function run(arg) { ${predicate} ${iteration} }`,
  method: `class Runner { static run(arg) { ${predicate} ${iteration} } } const run = Runner.run;`,
  enumeration: `function run(arg) { ${predicate}
    for (const key in value) if (check.equal(target.needle, key)) return true;
    return false;
  }`,
  ternary: `function run(arg) {
    const value = target.read(arg, target.key);
    if (check.empty(value) || !(value == null ? undefined : value.includes(target.needle))) return false;
    ${iteration}
  }`,
  withoutLoop: `function run(arg) { ${predicate} return true; }`,
};

function observe(make, mode) {
  const events = [];
  const failure = new Error(mode);
  function record(event) {
    events.push(event);
    if (event === mode) throw failure;
  }
  const target = {
    get read() {
      assert.equal(this, target);
      record('read getter');
      return function (arg, key) {
        assert.equal(this, target);
        assert.equal(arg, 7);
        assert.equal(key, 'key');
        record('read call');
        return mode === 'null' ? null : value;
      };
    },
    get key() { record('key'); return 'key'; },
    get needle() { record('needle'); return 'match'; },
  };
  const iterator = {
    index: 0,
    next() {
      assert.equal(this, iterator);
      record('next');
      if (this.index++ === 0) return {value: 'other', done: false};
      return {value: 'match', done: mode === 'exhausted'};
    },
    get return() {
      record('close getter');
      return function () {
        assert.equal(this, iterator);
        record('close call');
        return {};
      };
    },
  };
  const value = {
    other: 1,
    match: 2,
    get includes() {
      record('includes getter');
      return function (needle) {
        assert.equal(this, value);
        assert.equal(needle, 'match');
        record('includes call');
        return mode !== 'miss';
      };
    },
    split(separator) {
      assert.equal(this, value);
      assert.equal(separator, '|');
      record('split');
      return {[Symbol.iterator]() { record('iterator'); return iterator; }};
    },
  };
  const check = {
    empty(input) {
      assert.equal(this, check);
      assert.equal(input, mode === 'null' ? null : value);
      record('empty');
      return mode === 'short circuit';
    },
    equal(left, right) {
      assert.equal(this, check);
      record('equal');
      return left === right;
    },
  };
  const run = make(target, check, early => assert.throws(() => early(7), ReferenceError));
  try {
    return {value: run(7), events};
  } catch (error) {
    assert.equal(error, failure);
    return {thrown: true, events};
  }
}

const selectedArgument = 'sink.emit(input.tag, "prefix" + JSON.stringify(Array.from(input.value?.read() || [])) + "suffix");';
const composedCalls = {
  protectedCall: `try { ${selectedArgument} } catch (error) { return error; }`,
  afterCatch: `if (early()) { try { return input.read?.(); } catch (error) { throw error; } } ${selectedArgument}`,
};

const snapshots = `
export function bitwise(input) {
  const saved = input.read();
  const mask = saved > 0 ? 4 : 8;
  return saved & mask;
}
export function binary(input) {
  const saved = input.read();
  const sign = saved > 0 ? input.pos() : input.neg();
  return saved + sign;
}
export function hash(input) {
  let value = 0;
  for (let i = 0; i < input.length; i++) {
    value = (value << 5) - value + input.charCodeAt(i);
    value &= value > 0 ? 2147483647 : 4294967295;
  }
  return value + '';
}`;

function observeSnapshot(run, number, fault) {
  const events = [];
  const failure = new Error('snapshot');
  const mark = (event, value) => {
    events.push(event);
    if (event === fault) throw failure;
    return value;
  };
  let conversions = 0;
  const saved = {[Symbol.toPrimitive](hint) {
    events.push(hint);
    return mark(`convert ${++conversions}`, number);
  }};
  const input = {
    get read() { return mark('read getter', () => mark('read call', saved)); },
    pos() { return mark('positive', 7); },
    neg() { return mark('negative', 5); },
  };
  try {
    return {events, value: run(input)};
  } catch (error) {
    assert.equal(error, failure);
    return {events, thrown: true};
  }
}

function observeCall(run, bind, mode, fault) {
  const events = [];
  const error = new Error('sentinel');
  const at = (site, result) => {
    events.push(site);
    if (site === fault) throw error;
    return result;
  };
  const receiver = {};
  Object.defineProperty(receiver, 'emit', {configurable: true, get() {
    assert.equal(this, receiver);
    if (fault === 'noncallable') return at('outer getter', 1);
    return at('outer getter', function (tag, encoded) {
      assert.equal(this, receiver);
      at('outer call', undefined);
      events.push([tag, encoded]);
    });
  }});
  bind(receiver);
  const selected = {
    get read() {
      return at('inner getter', function () {
        assert.equal(this, selected);
        const iterable = {[Symbol.iterator]() {
          return at('iterator', [{toJSON() { return at('serialize', 7); }}][Symbol.iterator]());
        }};
        return at('inner call', mode === 'falsy' ? false : iterable);
      });
    },
  };
  const input = {
    get tag() {
      Object.defineProperty(receiver, 'emit', {get: () => assert.fail('outer member read after first argument')});
      return at('tag', 'label');
    },
    get value() { return at('optional base', mode === 'absent' ? null : selected); },
    read() { return at('early call', 'early'); },
  };
  const classify = result => result === error ? 'sentinel' : result instanceof TypeError ? 'TypeError' : result;
  try {
    return {events, returned: classify(run(input, () => mode === 'early'))};
  } catch (thrown) {
    assert.ok(thrown === error || thrown instanceof TypeError);
    return {events, thrown: classify(thrown)};
  }
}

const nestedReferences = {
  fallback: `export function make(service, value) {
    return () => {
      try { return service.send(value?.branch?.left ?? value?.branch?.right, value?.tail); }
      catch (error) { return error; }
    };
  }`,
  choice: `export function make(service, value) {
    return () => {
      try { return service.send(value?.flag ? value?.branch?.left : value?.branch?.right, value?.tail); }
      catch (error) { return error; }
    };
  }`,
  choiceFallback: `export function make(service, value) {
    return () => {
      try { return service.send(value?.flag ? value?.branch?.left : value?.right ?? 0, value?.tail); }
      catch (error) { return error; }
    };
  }`,
  choiceComputed: `export function make(service, value) {
    return () => {
      try { return service[value?.method](value?.flag ? value?.branch?.left : value?.right ?? 0, value?.tail); }
      catch (error) { return error; }
    };
  }`,
  sharedObservation: `export function make(service, value) {
    return () => {
      try {
        const retained = value?.right;
        return [service.send(value?.flag ? value?.branch?.left : retained ?? 0, value?.tail), retained];
      } catch (error) { return error; }
    };
  }`,
  overwritten: `export function make(service, value) {
    return () => {
      try {
        let retained = value?.right;
        if (value?.flag) retained = value?.replacement;
        return service.send(retained ?? 0, value?.tail);
      } catch (error) { return error; }
    };
  }`,
  separatePhi: `export function make(service, value) {
    return () => {
      try {
        const retained = value?.flag ? value?.right : value?.replacement;
        return service.send(value?.flag ? value?.branch?.left : retained ?? 0, value?.tail);
      } catch (error) { return error; }
    };
  }`,
  awaited: `export function make(service, value, prepare) {
    return async () => {
      try {
        const earlier = await prepare();
        return service.send(value?.branch?.left ?? value?.branch?.right, earlier, value?.tail);
      } catch (error) { return error; }
    };
  }`,
};

async function observeNestedReference(make, mode, fault) {
  const events = [];
  const failure = {};
  const record = (name, result) => {
    events.push(name);
    if (fault === name) throw failure;
    return result;
  };
  const selected = {
    get left() { return record('left', mode === 'falsy' ? 0 : mode === 'left' ? 11 : null); },
    get right() { return record('right', 23); },
  };
  let reads = 0;
  const value = {
    get flag() { return record('flag', mode === 'left'); },
    get method() { return record('key', 'send'); },
    get right() {
      const value = mode === 'falsy' ? 0 : mode === 'empty' ? undefined : mode === 'fallback' ? null : 29;
      return record('fallback input', value);
    },
    get replacement() { return record('replacement', 59); },
    get branch() {
      // Changes after the call's lookup and between the two optional chains
      // expose either a reacquired callee or a wrongly shared branch getter.
      Object.defineProperty(service, 'send', {get() { return record('reacquired'); }});
      if (mode === 'changing' && reads++ === 0) return record('branch', null);
      return record('branch', mode === 'empty' ? undefined : selected);
    },
    get tail() { return record('tail', 37); },
  };
  const service = {get send() {
    return record('lookup', fault === 'noncallable' ? 9 : function (...args) {
      return record('call', [this === service, ...args]);
    });
  }};
  const classify = result => result === failure ? 'sentinel' : result instanceof TypeError ? 'TypeError' : result;
  try {
    const result = await make(service, mode === 'absent' ? null : value, () => record('prepare', 43))();
    return {events, returned: classify(result)};
  } catch (thrown) {
    return {events, thrown: classify(thrown)};
  }
}

const differs = 'a.one !== b.one || a.two !== b.two || a.three !== b.three';
const selectionKeeps = {
  returnValue: `return ${differs} || a.more?.next !== b.more?.next;`,
  retainedValue: `const value = ${differs} || a.more?.next + b.more?.next > 10;
    observe(value);
    return value;`,
  predicate: `if (${differs} || a.more?.next + b.more?.next > 10 || a.four !== b.four) return observe(true);
    return observe(false);`,
  conjunction: `return a.one === b.one && a.two === b.two && a.three === b.three &&
    (a.more?.next ?? 0) === (b.more?.next ?? 0);`,
};

function observeSelectionKeep(run, mode, fault) {
  const events = [];
  const failure = {};
  const record = (name, value) => {
    events.push(name);
    if (fault === name) throw failure;
    return value;
  };
  const make = tag => {
    const result = {};
    for (const name of ['one', 'two', 'three', 'four']) {
      Object.defineProperty(result, name, {get() { return record(`${tag}.${name}`, tag === 'b' && mode === name ? 2 : 1); }});
    }
    Object.defineProperty(result, 'more', {get() {
      const item = mode === 'absent' && tag === 'a' ? null : {get next() {
        const value = mode === 'coercion'
          ? {valueOf() { return record(`${tag}.numeric`, 7); }}
          : mode === 'equal' ? 2 : tag === 'a' ? 3 : 9;
        return record(`${tag}.next`, value);
      }};
      return record(`${tag}.more`, item);
    }});
    return result;
  };
  try {
    return {events, returned: run(make('a'), make('b'), value => record(`observe:${value}`, value))};
  } catch (error) {
    return {events, thrown: error === failure ? 'sentinel' : String(error)};
  }
}

const scratch = mkdtempSync(join(tmpdir(), 'abcd-committed-selection-'));
let compared = 0;
try {
  for (const [name, implementation] of Object.entries(variants)) {
    const source = `export function make(initial, check, expose) {
      ${implementation}
      expose(run);
      const target = initial;
      return run;
    }`;
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, source);
    const expected = await import('data:text/javascript,' + encodeURIComponent(source));
    for (const level of [0, 1, 2]) {
      const out = join(scratch, `${name}-O${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(item => item.source_status !== 2);
      assert.equal(record.source_complete, true, `${name}/O${level}: ${JSON.stringify(record.source_failure)}`);
      const actual = await import(pathToFileURL(join(out, record.source)));
      for (const mode of ['success', 'null', 'short circuit', 'miss', 'exhausted', 'read getter',
        'key', 'read call', 'empty', 'includes getter', 'needle', 'includes call', 'split',
        'next', 'equal', 'close getter', 'close call']) {
        assert.deepEqual(observe(actual.make, mode), observe(expected.make, mode), `${name}/O${level} ${mode}`);
        compared++;
      }
    }
  }
  const dependency = join(scratch, 'dep.js');
  writeFileSync(dependency, 'export let sink; export function bind(value) { sink = value; }');
  const {bind} = await import(pathToFileURL(dependency));
  for (const optimization of [1, 2]) for (const [name, body] of Object.entries(composedCalls)) {
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, `import {sink} from './dep.js'; export function run(input, early) { ${body} }`);
    const expected = (await import(pathToFileURL(input))).run;
    for (const api of [12, 18]) {
      const output = join(scratch, `${name}-api${api}-O${optimization}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${optimization}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete && record.method_positions, `${name}/API${api} ${JSON.stringify(record?.source_failure)}`);
      const module = pathToFileURL(join(output, record.source));
      writeFileSync(new URL('dep.js', module), `export {sink} from ${JSON.stringify(pathToFileURL(dependency).href)};`);
      const actual = (await import(module)).run;
      for (const mode of ['present', 'absent', 'falsy', 'early']) {
        for (const fault of [undefined, 'outer getter', 'tag', 'optional base', 'inner getter', 'inner call',
          'iterator', 'serialize', 'outer call', 'noncallable', 'early call']) {
          assert.deepEqual(observeCall(actual, bind, mode, fault), observeCall(expected, bind, mode, fault),
            `${name}/API${api} ${mode} ${fault}`);
          ++compared;
        }
      }
    }
  }
  for (const optimization of [1, 2]) for (const [name, source] of Object.entries(nestedReferences)) {
    const input = join(scratch, `nested-${name}.js`);
    writeFileSync(input, source);
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).make;
    for (const api of [12, 18]) {
      const out = join(scratch, `nested-${name}-api${api}-O${optimization}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${optimization}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `nested-${name}/API${api} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(out, record.source)))).make;
      for (const mode of ['left', 'falsy', 'fallback', 'changing', 'empty', 'absent']) {
        for (const fault of [undefined, 'lookup', 'key', 'flag', 'branch', 'left', 'right',
          'fallback input', 'replacement', 'tail', 'prepare', 'call', 'noncallable']) {
          assert.deepEqual(await observeNestedReference(actual, mode, fault),
            await observeNestedReference(expected, mode, fault), `nested-${name}/API${api} ${mode} ${fault}`);
          compared++;
        }
      }
    }
  }
  for (const [name, body] of Object.entries(selectionKeeps)) {
    const source = `export function run(a, b, observe) { ${body} }`;
    const input = join(scratch, `keep-${name}.js`);
    writeFileSync(input, source);
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const out = join(scratch, `keep-${name}-api${api}-O${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--value-source']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `keep-${name}/API${api}/O${level} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(out, record.source)))).run;
      for (const mode of ['one', 'two', 'three', 'four', 'absent', 'equal', 'coercion']) {
        for (const fault of [undefined, 'a.one', 'b.three', 'a.more', 'b.more', 'a.next', 'b.next', 'a.numeric', 'b.numeric']) {
          assert.deepEqual(observeSelectionKeep(actual, mode, fault), observeSelectionKeep(expected, mode, fault),
            `keep-${name}/API${api}/O${level} ${mode} ${fault}`);
          compared++;
        }
      }
    }
  }
  const snapshotInput = join(scratch, 'snapshots.js');
  writeFileSync(snapshotInput, snapshots);
  const expected = await import('data:text/javascript,' + encodeURIComponent(snapshots));
  for (const level of [0, 1, 2]) {
    const out = join(scratch, `snapshots-O${level}`);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${out}.abc`, snapshotInput]);
    execFileSync(engine, [`${out}.abc`, out, '--value-source']);
    const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
    const record = manifest.records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `snapshots/O${level}: ${JSON.stringify(record?.source_failure)}`);
    const actual = await import(pathToFileURL(join(out, record.source)));
    for (const name of ['bitwise', 'binary']) for (const number of [-13, 0, 11])
      for (const fault of [undefined, 'read getter', 'read call', 'convert 1', 'convert 2', 'positive', 'negative']) {
        assert.deepEqual(observeSnapshot(actual[name], number, fault), observeSnapshot(expected[name], number, fault));
        compared++;
      }
    for (const input of ['', 'abc', '字节', '😀', 'abcdefgh'.repeat(40)]) {
      assert.equal(actual.hash(input), expected.hash(input));
      compared++;
    }
  }
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
console.log(`${compared} guarded call and committed selection behavior comparisons`);
