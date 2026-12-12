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
    for (const opt of [0, 2]) {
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

try {
  await checkSinglePass();
  const original = await load(source);
  const input = join(directory, 'fixture.mjs');
  writeFileSync(input, source);
  let comparisons = 0;
  for (const opt of [0, 2]) {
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
