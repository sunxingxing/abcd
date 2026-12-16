// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const awaited = 'await supplier.read()';
const variants = {
  disjunction: `return owner.write(key, (${awaited}) || '');`,
  nullish: `return owner.write(key, (${awaited}) ?? 'fallback');`,
  conjunction: `return owner.write(key, (${awaited}) && extra());`,
  conditional: `return owner.write(key, (${awaited}) ? 1 : 2);`,
  computed: `return owner[key]('computed', (${awaited}) || '');`,
  caught: `try { return owner.write(key, (${awaited}) || ''); } catch (error) { return error; }`,
  earlierArgument: `return owner.write(extra(), (${awaited}) || '');`,
  twoAwaits: `return owner.write(await supplier.first(), (${awaited}) || '');`,
  laterAwait: `return owner.write((${awaited}) || '', await supplier.first());`,
  nestedAwait: `return owner.write(key, (await supplier.read(await supplier.first())) || '');`,
  twoSelections: `return owner.write((await supplier.first()) ?? 'first fallback', (${awaited}) || '');`,
};
const afterAwait = {
  splitShortCircuit: `return await root.receiver.write(gate ? false : (flags.selected || false));`,
  caughtShortCircuit: `try { return await root.receiver.write(gate ? false : (flags.selected || false)); }
    catch (error) { return error; }`,
  distinctArms: `return await root.receiver.write(gate ? null : flags.skip ? 0 : (flags.selected || false));`,
  computedAfterAwait: `return await root.receiver[key](gate ? false : (flags.selected || false));`,
};
const armAwaits = {
  trueArm: `try { return owner.write(extra(), gate ? ${awaited} : gate); }
    catch (error) { return error; }`,
  falseArm: `return owner.write(extra(), gate ? gate : ${awaited});`,
  bothArms: `return owner.write(extra(), gate ? ${awaited} : await supplier.first());`,
  shortCircuitArm: `return owner.write(extra(), gate ?? (${awaited}));`,
  compoundPredicate: `return owner.write(key, gate == null || gate === false ? ${awaited} : gate, extra());`,
};
const capturedAwait = `export function capturedAwait(decode) {
  return async function (owner, input, key) {
    try { return owner.write(key, await decode(input.value ?? 'fallback')); }
    catch (error) { return error; }
  };
}`;
const savedStates = {
  literal: 'if (gate) saved = null; else saved = false;',
  parameter: 'if (gate) saved = value; else saved = fallback;',
  phi: 'saved = gate ? supplier.left : supplier.right;',
};
const savedAwaitShapes = {
  single: ['await supplier.next()', ''],
  consecutive: ['await supplier.next(), await supplier.last()', ''],
  laterRead: ['await supplier.next()', 'saved = supplier.after;'],
};

const guardedStoreShapes = {
  guardedLateAwait: ['', 'observe.finish(await observe("after", read), read());'],
  guardedEarlyAwait: ['observe.finish(await observe("first", read), read());', 'await observe("after", read);'],
  guardedLiteral: ['', 'observe.finish({ with: read(), value: order?.next?.id === order?.prior?.id ? "a" : "b" });'],
  guardedSelection: ['', 'observe.finish(await observe("after", read), order ? observe.left : observe.right);'],
};
const guardedStoreSources = Object.entries(guardedStoreShapes).map(([name, [first, last]]) => {
  const beforeStore = first || 'observe("first", read);';
  return `export async function ${name}(observe, order) {
    let value = 17;
    const read = () => value;
    let state = 0;
    try {
      ${beforeStore}
      state = 1;
      value = 41;
      state = 2;
      ${last}
      return [read(), state];
    } catch (error) {
      observe("caught", read);
      return [read(), state, error];
    }
  }`;
});

async function observeGuardedStore(run, fault, flag) {
  const error = new Error('original failure');
  const events = [];
  function note(name, ...values) {
    events.push([name, ...values]);
    if (name === fault) throw error;
  }
  function observe(name, read) {
    note(name, read());
    return {get then() {
      note(`${name} then getter`, read());
      return (resolve, reject) => {
        events.push([`${name} resume`, read()]);
        if (fault === `${name} reject`) reject(error);
        else resolve(name);
      };
    }};
  }
  Object.defineProperties(observe, {
    finish: {get() {
      note('member getter');
      return function (...args) {
        assert.equal(this, observe);
        note('member call', ...args);
      };
    }},
    left: {get() { note('left'); return 'left'; }},
    right: {get() { note('right'); return 'right'; }},
  });
  const order = flag ? {
    get next() { note('next'); return {get id() { note('next id'); return 42; }}; },
    get prior() { note('prior'); return {get id() { note('prior id'); return 42; }}; },
  } : null;
  try {
    const result = await run(observe, order);
    if (result.length === 3) assert.equal(result.pop(), error);
    return {events, result};
  } catch (thrown) {
    assert.equal(thrown, error);
    return {events, thrown: true};
  }
}

async function observeSavedAwait(run, fault, gate) {
  const events = [];
  const original = new Error('original error');
  const value = {}, fallback = {}, left = {}, right = {};
  const note = name => {
    events.push(name);
    if (fault === name) throw original;
  };
  const owner = {};
  Object.defineProperty(owner, 'write', {configurable: true, get() {
    note('callee getter');
    return function (...args) {
      assert.equal(this, owner);
      note('call');
      return args;
    };
  }});
  function suspension(name) {
    note(name);
    return {get then() {
      note(`${name} then`);
      return (resolve, reject) => {
        events.push(`${name} resumed`);
        Object.defineProperty(owner, 'write', {value: () => assert.fail('callee reloaded')});
        if (fault === `${name} reject`) reject(original);
        else resolve(name);
      };
    }};
  }
  const supplier = {
    before() { note('before'); },
    get left() { note('left'); return left; },
    get right() { note('right'); return right; },
    get first() { note('first argument'); return 'first'; },
    next() { return suspension('next'); },
    last() { return suspension('last'); },
    get after() { note('after'); return undefined; },
  };
  const result = await run(owner, supplier, value, fallback, gate);
  if (result[1] !== original) return {events, result};
  const objects = [value, fallback, left, right];
  const identity = objects.indexOf(result[0]);
  return {events, saved: identity === -1 ? result[0] : ['initial', 'fallback', 'left', 'right'][identity]};
}

async function observe(run, name, value, failure, gate) {
  const events = [];
  const error = new Error('original error');
  const note = event => {
    events.push(event);
    if (event === failure) throw error;
  };
  function write(...args) {
    assert.equal(this, owner);
    note('call');
    return args;
  }
  const owner = {};
  Object.defineProperty(owner, 'write', {configurable: true, get() {
    assert.equal(this, owner);
    note('callee getter');
    return failure === 'noncallable' ? 1 : write;
  }});
  const key = name === 'computed' ? {
    [Symbol.toPrimitive]() { note('coerce key'); return 'write'; },
  } : 'named';
  const supplier = {
    first() {
      assert.equal(this, supplier);
      note('first argument');
      return {then(resolve) { note('first resumption'); resolve('first'); }};
    },
    get read() {
      assert.equal(this, supplier);
      note('supplier getter');
      return function (...args) {
        assert.equal(this, supplier);
        assert.deepEqual(args, name === 'capturedAwait' ? [gate ?? 'fallback'] :
          name === 'nestedAwait' ? ['first'] : []);
        note('supplier call');
        return {get then() {
          note('then getter');
          return function (resolve, reject) {
            note('then call');
            queueMicrotask(() => {
              events.push('replace callee');
              Object.defineProperty(owner, 'write', {value: () => assert.fail('callee read after suspension')});
              if (failure === 'reject') reject(error);
              else resolve(value);
            });
          };
        }};
      };
    },
  };
  function extra() { note('extra'); return 'extra'; }
  try {
    const result = await (name === 'capturedAwait'
      ? run(value => { note('decode'); return supplier.read(value); })(owner,
          {get value() { note('argument getter'); return gate; }}, key)
      : run(owner, supplier, key, extra, gate));
    if (Array.isArray(result)) return {events, result};
    assert.ok(result === error || result instanceof TypeError);
    return {events, caught: result === error ? 'original' : 'TypeError'};
  } catch (thrown) {
    assert.ok(thrown === error || thrown instanceof TypeError);
    return {events, thrown: thrown === error ? 'original' : 'TypeError'};
  }
}

async function observeAfterAwait(run, gate, value, failure) {
  const events = [];
  const error = new Error('original error');
  const note = event => {
    events.push(event);
    if (event === failure) throw error;
  };
  const receiver = {
    get write() {
      note('callee getter');
      if (failure === 'noncallable') return 1;
      return function (argument) {
        assert.equal(this, receiver);
        note('call');
        return argument;
      };
    },
  };
  const root = {get receiver() { note('base getter'); return receiver; }};
  const flags = {
    get skip() { note('second test'); return value === null; },
    get selected() { note('argument getter'); return value; },
  };
  const key = {[Symbol.toPrimitive]() { note('coerce key'); return 'write'; }};
  const prior = async () => { note('prior await'); return gate; };
  try {
    const result = await run(root, flags, prior, key);
    return {events, result: result === error ? 'original' : result instanceof TypeError ? 'TypeError' : result};
  } catch (thrown) {
    assert.ok(thrown === error || thrown instanceof TypeError);
    return {events, thrown: thrown === error ? 'original' : 'TypeError'};
  }
}

const scratch = mkdtempSync(join(tmpdir(), 'abcd-await-selection-arguments-'));
let compared = 0;
let resumedComparisons = 0;
let guardedComparisons = 0;
try {
  const savedAwait = Object.entries(savedStates).flatMap(([state, update]) =>
    Object.entries(savedAwaitShapes).map(([shape, [args, suffix]]) => ({name: `${state}_${shape}`, body: `
      let saved = value;
      try {
        supplier.before();
        ${update}
        const result = owner.write(supplier.first, ${args});
        ${suffix}
        return result;
      } catch (error) { return [saved, error]; }
    `})));
  const source = [
    ...Object.entries(variants).map(([name, body]) =>
      `export async function ${name}(owner, supplier, key, extra) { ${body} }`),
    ...Object.entries(armAwaits).map(([name, body]) =>
      `export async function ${name}(owner, supplier, key, extra, gate) { ${body} }`),
    ...Object.entries(afterAwait).map(([name, body]) =>
      `export async function ${name}(root, flags, prior, key) { const gate = await prior(); ${body} }`),
    ...savedAwait.map(({name, body}) => `export async function ${name}(owner, supplier, value, fallback, gate) { ${body} }`),
    capturedAwait,
    ...guardedStoreSources,
  ].join('\n');
  const input = join(scratch, 'await_selections.js');
  writeFileSync(input, source);
  const expected = await import('data:text/javascript,' + encodeURIComponent(source));
  for (const api of [12, 18]) for (const level of [0, 1, 2]) {
    const label = `API${api}/O${level}`;
    const out = join(scratch, `api${api}-O${level}`);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
      `--opt-level=${level}`, `--output=${out}.abc`, input]);
    execFileSync(engine, [`${out}.abc`, out, '--workers', '8', '--debug-artifacts']);
    const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
    const [record] = manifest.records.filter(row => row.source_status !== 2);
    assert.equal(record.source_complete, true, `${label}: ${JSON.stringify(record.source_failure)}`);
    const actual = await import(pathToFileURL(join(out, record.source)));
    for (const name of Object.keys(guardedStoreShapes)) for (const flag of [false, true]) {
      for (const fault of [undefined, 'first', 'first then getter', 'first reject', 'after',
        'after then getter', 'after reject', 'member getter', 'member call', 'left', 'right',
        'next', 'next id', 'prior', 'prior id', 'caught']) {
        assert.deepEqual(await observeGuardedStore(actual[name], fault, flag),
          await observeGuardedStore(expected[name], fault, flag), `${name}/${label}/${flag}/${fault}`);
        guardedComparisons++;
      }
    }
    for (const {name} of savedAwait) for (const gate of [false, true]) {
      for (const fault of [undefined, 'before', 'left', 'right', 'callee getter', 'first argument',
        'next', 'next then', 'next reject', 'last', 'last then', 'last reject', 'call', 'after']) {
        assert.deepEqual(await observeSavedAwait(actual[name], fault, gate),
          await observeSavedAwait(expected[name], fault, gate), `${name}/${label}/${gate}/${fault}`);
        resumedComparisons++;
      }
    }
    for (const value of [undefined, null, false, 0, '', 'selected']) {
      for (const failure of [undefined, 'callee getter', 'argument getter', 'decode', 'supplier getter',
        'supplier call', 'then getter', 'then call', 'reject', 'call', 'noncallable']) {
        assert.deepEqual(await observe(actual.capturedAwait, 'capturedAwait', 'resumed', failure, value),
          await observe(expected.capturedAwait, 'capturedAwait', 'resumed', failure, value),
          `capturedAwait/${label}/${value}/${failure}`);
        compared++;
      }
    }
    for (const name of Object.keys(variants)) {
      for (const value of [undefined, null, false, 0, -0, NaN, '', 'resumed', {}, Symbol('value')]) {
        for (const failure of [undefined, 'callee getter', 'coerce key', 'extra', 'first argument', 'first resumption',
          'supplier getter', 'supplier call', 'then getter', 'then call', 'reject', 'call', 'noncallable']) {
          assert.deepEqual(await observe(actual[name], name, value, failure),
            await observe(expected[name], name, value, failure), `${name}/O${level}, ${typeof value}, ${failure}`);
          compared++;
        }
      }
    }
    for (const name of Object.keys(afterAwait)) {
      for (const gate of [undefined, 0, 1, false, true, {}, Symbol('gate')]) {
        for (const value of [undefined, null, false, 0, -0, NaN, '', 'selected', {}, Symbol('selected')]) {
          for (const failure of [undefined, 'prior await', 'base getter', 'coerce key', 'callee getter', 'second test',
            'argument getter', 'call', 'noncallable']) {
            assert.deepEqual(await observeAfterAwait(actual[name], gate, value, failure),
              await observeAfterAwait(expected[name], gate, value, failure), `${name}/O${level}, ${typeof gate}, ${typeof value}, ${failure}`);
            compared++;
          }
        }
      }
    }
    for (const name of Object.keys(armAwaits)) {
      for (const gate of [undefined, null, false, true, 0, 1, {}]) {
        for (const value of [null, 'resumed', {}]) {
          for (const failure of [undefined, 'callee getter', 'extra', 'first argument', 'supplier getter',
            'supplier call', 'then getter', 'then call', 'reject', 'call', 'noncallable']) {
            assert.deepEqual(await observe(actual[name], name, value, failure, gate),
              await observe(expected[name], name, value, failure, gate), `${name}/O${level}, ${gate}, ${failure}`);
            compared++;
          }
        }
      }
    }
  }
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
console.log(`${compared} awaited selection argument, ${resumedComparisons} staged await and ` +
  `${guardedComparisons} guarded lexical store comparisons`);
