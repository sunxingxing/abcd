// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'for-in-source-tests-'));
const source = `
export function run(object, observe) {
  for (const key in object) {
    const value = object[key];
    if (key == null) continue;
    observe("key", key, value);
    observe("undefined", key === undefined);
    observe("nested", !(key !== undefined));
    if (!key) observe("empty key", key);
  }
}
`;
const load = async text => (await import(`data:text/javascript,${encodeURIComponent(text)}`)).run;

function trace(run, keys, inherited, fault) {
  const events = [];
  const thrown = {};
  const at = (site, ...values) => {
    events.push([site, ...values]);
    if (site === fault) throw thrown;
  };
  const proto = Object.create(null);
  if (inherited) Object.defineProperty(proto, 'inherited', {
    enumerable: true,
    get() { at('read', 'inherited'); return 'prototype value'; },
  });
  const object = Object.create(proto);
  for (const key of keys) Object.defineProperty(object, key, {
    enumerable: true,
    get() { at('read', key); return `value for ${key}`; },
  });
  try {
    run(object, at);
    return {events, threw: false};
  } catch (error) {
    assert.equal(error, thrown);
    return {events, threw: true};
  }
}

async function checkSinglePass() {
  const variants = [
    ['return', 'for (const key in object) return observe(key); return "empty";'],
    ['break', 'let key = "empty"; for (key in object) { observe(key); break; } return key;'],
    ['throw', 'for (const key in object) { observe(key); throw failure; } return "empty";'],
    ['mixed', 'for (const key in object) { if (observe(key)) return key; throw failure; } return "empty";'],
    ['nested', `for (const candidate of object) {
      for (const key in candidate) { observe(key); break; }
    } return "done";`],
  ];
  function invoke(run, variant, keys, inherited, fault, selected) {
    const log = [];
    const failure = {};
    const objects = () => {
      const target = Object.assign(Object.create(inherited ? {parent: 1} : null),
        Object.fromEntries(keys.map((key, index) => [key, index])));
      return new Proxy(target, {
        ownKeys(object) {
          log.push(['keys']);
          if (fault === 'keys') throw failure;
          return Reflect.ownKeys(object);
        },
        getOwnPropertyDescriptor(object, key) {
          log.push(['descriptor', key]);
          if (fault === 'descriptor') throw failure;
          return Reflect.getOwnPropertyDescriptor(object, key);
        },
      });
    };
    const input = variant === 'nested' ? [objects(), objects()] : objects();
    try {
      return [run(input, key => {
        log.push(['body', key]);
        if (fault === 'body') throw failure;
        return selected;
      }, failure), log];
    } catch (error) {
      assert.equal(error, failure);
      return ['exact throw', log];
    }
  }
  let comparisons = 0;
  for (const [name, body] of variants) {
    const text = `export function run(object, observe, failure) { ${body} }`;
    const original = await load(text);
    const input = join(directory, `${name}.mjs`);
    writeFileSync(input, text);
    for (const opt of [0, 1, 2]) {
      const output = join(directory, `${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, `${name}/O${opt}: ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const keys of [[], [''], ['10', '2', 'last']]) {
        for (const inherited of [false, true]) {
          for (const fault of [undefined, 'keys', 'descriptor', 'body']) {
            const choices = name === 'mixed' ? [false, true] : [true];
            for (const selected of choices) {
              assert.deepEqual(invoke(recovered, name, keys, inherited, fault, selected),
                invoke(original, name, keys, inherited, fault, selected), `${name}/O${opt}/${fault}`);
              ++comparisons;
            }
          }
        }
      }
    }
  }
  console.log(`Single-pass for-in: ${comparisons} behavior comparisons passed`);
}

async function checkModuleEnumeration() {
  const fixtures = {
    captured: 'for (const key in fixture.object) { readers.push(() => key); fixture.observe(key); }',
    updated: `let count = 0;
      for (let key in fixture.object) {
        const before = key, position = ++count;
        readers.push(() => [before, key, position, count]);
        if (key === "a") key += "!";
      }`,
    nested: `for (const key in fixture.object) {
      for (const child in fixture.object[key]) { readers.push(() => [key, child]); fixture.observe(child); }
    }`,
    continued: `for (const key in fixture.object) {
      if (key === "skip") continue;
      readers.push(() => key); fixture.observe(key);
    }`,
    earlyExit: 'for (const key in fixture.object) { readers.push(() => key); fixture.observe(key); break; }',
    caught: `try { for (const key in fixture.object) { readers.push(() => key); fixture.observe(key); } }
      catch (error) { fixture.caught(error); }`,
    noEnumeration: 'for (const key of Object.keys(fixture.object)) { readers.push(() => key); fixture.observe(key); }',
  };
  let version = 0;
  async function observe(text, keys, inherited, fault) {
    const events = [];
    const failure = {};
    const step = (site, detail) => {
      events.push([site, detail]);
      if (site === fault) throw failure;
    };
    const proto = inherited ? {parent: {inheritedChild: 2}} : null;
    const target = Object.assign(Object.create(proto), Object.fromEntries(keys.map(key => [key, {child: 1}])));
    const object = new Proxy(target, {
      ownKeys(input) { step('keys'); return Reflect.ownKeys(input); },
      getOwnPropertyDescriptor(input, key) { step('descriptor', key); return Reflect.getOwnPropertyDescriptor(input, key); },
      get(input, key, receiver) { step('read', key); return Reflect.get(input, key, receiver); },
    });
    const previous = Object.getOwnPropertyDescriptor(globalThis, '__moduleEnumerationFixture');
    Object.defineProperty(globalThis, '__moduleEnumerationFixture', {configurable: true, value: {
      object, observe(key) { step('loop body', key); }, caught(error) { assert.equal(error, failure); step('caught'); },
    }});
    try {
      const module = await import(`data:text/javascript,${encodeURIComponent(text)}#${++version}`);
      return {events, result: module.readers.map(read => read())};
    } catch (error) {
      assert.equal(error, failure);
      return {events, threw: true};
    } finally {
      if (previous) Object.defineProperty(globalThis, '__moduleEnumerationFixture', previous);
      else delete globalThis.__moduleEnumerationFixture;
    }
  }
  let comparisons = 0;
  for (const [name, body] of Object.entries(fixtures)) {
    const original = `const fixture = globalThis.__moduleEnumerationFixture; export const readers = []; ${body}`;
    const input = join(directory, `module-${name}.mjs`);
    writeFileSync(input, original);
    for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
      const label = `module-${name}-API${api}-O${opt}`;
      const output = join(directory, label), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, `${label}: ${JSON.stringify(record?.source_failure ?? record?.source_causes)}`);
      const recovered = readFileSync(join(output, record.source), 'utf8');
      for (const keys of [[], ['a'], ['z', '10', '2', 'skip', 'a']]) for (const inherited of [false, true]) {
        for (const fault of [undefined, 'keys', 'descriptor', 'read', 'loop body']) {
          assert.deepEqual(await observe(recovered, keys, inherited, fault), await observe(original, keys, inherited, fault),
            `${label}/${JSON.stringify(keys)}/${inherited}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`Module for-in: ${comparisons} behavior comparisons passed`);
}

try {
  await checkSinglePass();
  await checkModuleEnumeration();
  const original = await load(source);
  const input = join(directory, 'fixture.mjs');
  writeFileSync(input, source);
  let comparisons = 0;
  for (const opt of [0, 1, 2]) {
    const output = join(directory, `O${opt}`);
    const abc = output + '.abc';
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
      `--opt-level=${opt}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record);
    assert.equal(record.source_complete, true, `O${opt}: ${JSON.stringify(record.source_failure)}`);
    const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
    for (const keys of [[], [''], ['a'], ['10', '2', 'x', '']]) {
      for (const inherited of [false, true]) {
        for (const fault of [undefined, 'read', 'key', 'undefined', 'nested', 'empty key']) {
          assert.deepEqual(trace(recovered, keys, inherited, fault), trace(original, keys, inherited, fault),
            `O${opt}/${JSON.stringify(keys)}/${inherited}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(JSON.stringify({comparisons}));
} finally {
  rmSync(directory, {recursive: true, force: true});
}
