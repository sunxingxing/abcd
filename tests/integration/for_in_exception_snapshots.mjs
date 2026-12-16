// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-enumeration-snapshots-'));
const cases = [
  ['key', 'for (const key in input) { saved = key; visit(key); }'],
  ['dynamic', 'for (const key in input) { saved = visit(key); }'],
  ['constant', 'for (const key in input) { saved = false; visit(key); }'],
  ['continue', `for (const key in input) {
    if (choose(key)) { saved = visit(key); continue; }
    visit(key);
  }`],
  ['separate-continues', `for (const key in input) {
    if (key === 'a') { saved = visit(key); continue; }
    if (choose(key)) { saved = key; continue; }
    visit(key);
  }`],
  ['shared-catch', `for (const key in input) { saved = visit(key); }
    saved = visit(null);
    for (const key in input) { saved = key; visit(key); }`],
  ['nested-rethrow', `try { for (const key in input) { saved = visit(key); } }
    catch (error) { throw error; }`],
  ['observable-rethrow', `try { for (const key in input) { saved = visit(key); } }
    catch (error) { visit(1); throw error; }`],
  ['nested-enumerations', `for (const key in input) {
    for (const inner in input) { saved = visit(inner); }
    saved = visit(key);
  }`],
  ['nested-iterator', `for (const key in input) {
    try { for (const value of [key]) { saved = visit(value); } }
    catch (error) { visit(error); saved = key; }
  }`],
  ['break', 'for (const key in input) { saved = visit(key); if (choose(key)) break; }'],
  ['finally', `try { for (const key in input) { saved = visit(key); } }
    finally { visit(0); }`],
  ['closure', `for (const key in input) { const read = () => key; saved = visit(read()); }`],
  ['two-slots', `for (const key in input) { saved = key; other = visit(key); }`, '[saved, other]'],
  ['mixed-snapshots', `other = visit('fixed');
    for (const key in input) { saved = visit(key); }`, '[saved, other]'],
  ['stable', 'for (const key in input) { visit(key); }'],
  ['forwarded-key', `for (const key in input) {
    saved = visit.call(input, input[key], choose(key) ? 'fixed' : key);
  }`],
];

const thrown = Object.freeze({kind: 'thrown'});
const savedResult = Object.freeze({kind: 'saved'});
const fixedResult = Object.freeze({kind: 'fixed'});
function trace(run, failure, chooseFirst, length) {
  const events = [];
  function checkpoint(event) {
    events.push(event);
    if (event === failure) throw thrown;
  }
  let acquisition = 0;
  const keys = ['a', 'b', 'c'].slice(0, length);
  const input = new Proxy(Object.fromEntries(keys.map(key => [key, true])), {
    ownKeys(target) {
      checkpoint(`keys:${++acquisition}`);
      return Reflect.ownKeys(target);
    },
    getOwnPropertyDescriptor(target, key) {
      checkpoint(`descriptor:${acquisition}:${key}`);
      return Reflect.getOwnPropertyDescriptor(target, key);
    },
    get(target, key, receiver) {
      checkpoint(`read:${key}`);
      return Reflect.get(target, key, receiver);
    },
  });
  const visit = key => {
    if (typeof key === 'object' && key !== null) {
      assert.equal(key, thrown);
      events.push('caught');
    } else checkpoint(`visit:${key}`);
    return key === 'fixed' ? fixedResult : savedResult;
  };
  Object.defineProperty(visit, 'call', {get() {
    checkpoint('callee');
    return function(receiver, previous, key) {
      assert.equal(this, visit);
      assert.equal(receiver, input);
      assert.equal(previous, true);
      return visit(key);
    };
  }});
  const value = run(input, visit, key => chooseFirst ? key === 'a' : key === 'b');
  const observe = value => {
    if (Array.isArray(value)) return value.map(observe);
    if (value === savedResult) return 'saved identity';
    if (value === fixedResult) return 'fixed identity';
    return value;
  };
  return {events, result: observe(value)};
}

let comparisons = 0;
try {
  for (const [name, body, observed = 'saved'] of cases) {
    const code = `export function run(input, visit, choose) {
      let saved = "initial", other = null;
      try { ${body} }
      catch (error) { visit(error); return ${observed}; }
      return ${observed};
    }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(code))).run;
    const source = join(root, name + '.js');
    writeFileSync(source, code);
    for (const level of [0, 1, 2]) {
      const label = `${name}-O${level}`;
      const output = join(root, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=12',
        `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--value-source', '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(record.source_complete, `${label} ${JSON.stringify(record.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (const length of [0, 1, 3])
        for (const choose of [false, true])
          for (const failure of [undefined, 'keys:1', 'descriptor:1:a', 'descriptor:1:b', 'descriptor:1:c',
            'visit:a', 'visit:b', 'visit:c', 'visit:fixed', 'visit:null', 'keys:2', 'descriptor:2:a', 'descriptor:2:b',
            'callee', 'read:a', 'read:b']) {
            assert.deepEqual(trace(run, failure, choose, length), trace(expected, failure, choose, length), label);
            ++comparisons;
          }
    }
  }
  console.log(`${comparisons} O0/O2 enumeration snapshot comparisons`);
} finally {
  rmSync(root, {recursive: true, force: true});
}
