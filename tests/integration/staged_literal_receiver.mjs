// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'staged-literal-receiver-'));
const array = '[error?.name, error?.message, error?.code]';
const fixtures = [
  ['catch_named', `try { return work(); } catch (error) {
    return api.getLogger().fail(meta.kind, "failed: " + ${array}.join("|"));
  }`],
  ['catch_computed', `try { return work(); } catch (error) {
    return api.getLogger().fail(meta.kind, "failed: " + ${array}[meta.method]("|"));
  }`],
  ['property', `const error = work();
    return api.getLogger().fail(meta.kind, {first: error?.name, last: error?.code}[meta.method]);`],
  ['shared', `const error = work();
    const items = ${array};
    api.inspect(items);
    return api.getLogger().fail(meta.kind, "failed: " + items.join("|"));`],
];

const load = async source => (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;

function observe(run, name, initialized, fault) {
  const events = [];
  const token = {};
  let savedArray;
  const at = (label, value) => {
    events.push(label);
    if (label === fault) throw token;
    return value;
  };
  const deferred = {toString() { return at('coerce', 'message'); }};
  const error = initialized ? {
    get name() { return at('name', 'Error'); },
    get message() { return at('message', deferred); },
    get code() { return at('code', 7); },
  } : null;
  const originalJoin = Object.getOwnPropertyDescriptor(Array.prototype, 'join');
  Object.defineProperty(Array.prototype, 'join', {
    configurable: true,
    get() {
      const receiver = this;
      return at('lookup join', function(separator) {
        assert.equal(this, receiver);
        assert.ok(Array.isArray(this));
        if (name === 'shared') assert.equal(this, savedArray);
        at('invoke join');
        return Reflect.apply(originalJoin.value, this, [separator]);
      });
    },
  });
  const logger = {get fail() {
    return at('lookup fail', function(kind, message) {
      assert.equal(this, logger);
      assert.equal(kind, 23);
      return at('invoke fail', message);
    });
  }};
  const api = {
    getLogger() { return at('get logger', logger); },
    inspect(value) { at('observe array'); savedArray = value; value[2] = 'changed'; },
  };
  const meta = {
    get kind() { return at('kind', 23); },
    get method() { return at('key', name === 'property' ? 'last' : 'join'); },
  };
  const work = () => {
    at('work');
    if (name.startsWith('catch_')) throw error;
    return error;
  };
  try {
    return {events, value: run(api, meta, work)};
  } catch (error) {
    assert.equal(error, token);
    return {events, threw: true};
  } finally {
    Object.defineProperty(Array.prototype, 'join', originalJoin);
  }
}

function observeWrapped(run, present, fault) {
  const events = [];
  const failure = {};
  const at = (name, value) => {
    events.push(name);
    if (name === fault) throw failure;
    return value;
  };
  const api = {get member() {
    return at('lookup', function(value) {
      assert.equal(this, api);
      return at('member', value);
    });
  }};
  const raw = {
    get item() { return at('item', present && {toString() { return at('string', 'item'); }}); },
    get a() { return at('a', 'A'); },
    get b() { return at('b', 'B'); },
    get c() { return at('c', 'C'); },
    get d() { return at('d', 'D'); },
    get e() { return at('e', 'E'); },
    get f() { return at('f', 'F'); },
  };
  const merge = (first, second) => {
    Object.defineProperty(api, 'member', {value: () => assert.fail('member read a second time')});
    return at('merge', [first, second]);
  };
  const wrap = value => at('wrap', value);
  const fail = error => {
    assert.equal(error, failure);
    return at('catch', 'caught');
  };
  const originalJoin = Object.getOwnPropertyDescriptor(Array.prototype, 'join');
  Object.defineProperty(Array.prototype, 'join', {
    configurable: true,
    get() {
      const receiver = this;
      return at('lookup join', function(separator) {
        assert.equal(this, receiver);
        return at('join', Reflect.apply(originalJoin.value, this, [separator]));
      });
    },
  });
  try { return {events, value: run(api, merge, raw, fail, wrap)}; }
  catch (error) { assert.equal(error, failure); return {events, threw: true}; }
  finally { Object.defineProperty(Array.prototype, 'join', originalJoin); }
}

async function checkWrappedArguments() {
  let comparisons = 0;
  const value = '[raw.a, raw.b, raw.c, raw.d, item && String(item), undefined, raw.e, raw.f].join("|")';
  const merged = `merge({page: {name: ${value}}}, {value: {tail: 1}})`;
  for (const [name, expression] of [['merge', merged], ['wrapped', `wrap(${merged})`]]) {
    const source = `export function run(api, merge, raw, fail, wrap) {
      const item = raw.item;
      try { return api.member(${expression}); } catch (error) { return fail(error); }
    }`;
    const input = join(directory, `argument-${name}.js`);
    writeFileSync(input, source);
    const original = await load(source);
    for (const opt of [0, 1, 2]) {
      const out = join(directory, `argument-${name}-O${opt}`);
      const abc = out + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt}: ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(out, record.source), 'utf8'));
      for (const present of [false, true]) {
        const expected = observeWrapped(original, present);
        for (const fault of [undefined, ...expected.events]) {
          assert.deepEqual(observeWrapped(recovered, present, fault), observeWrapped(original, present, fault),
            `${name}/O${opt}/${present}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

try {
  let comparisons = 0;
  for (const [name, body] of fixtures) {
    const source = `export function run(api, meta, work) { ${body} }`;
    const input = join(directory, name + '.mjs');
    writeFileSync(input, source);
    const original = await load(source);
    for (const opt of [0, 1, 2]) {
      const output = join(directory, `${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record);
      assert.equal(record.source_complete, true, `${name}/O${opt}: ${JSON.stringify(record.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const initialized of [false, true]) {
        const expected = observe(original, name, initialized);
        for (const fault of [undefined, ...expected.events.filter(label => label !== 'work' || !name.startsWith('catch_'))]) {
          assert.deepEqual(observe(recovered, name, initialized, fault),
            observe(original, name, initialized, fault), `${name}/O${opt}/${initialized}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(JSON.stringify({comparisons, wrappedArguments: await checkWrappedArguments()}));
} finally {
  rmSync(directory, {recursive: true, force: true});
}
