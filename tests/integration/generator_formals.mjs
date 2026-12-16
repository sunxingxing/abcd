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
  defaulted: 'function* run({a, b, c} = {}) { yield [a, b, c]; }',
  required: 'function* run({a: x, "b-b": y, __proto__: z}) { yield [x, y, z]; }',
  multiple: 'function* run({a}, {b, c}) { yield [a, b, c]; }',
  async: 'async function* run({a, b, c} = {}) { yield [a, b, c]; }',
  bodyTemporary: `function* run({a, b, c} = {}) {
    let result;
    try { if (a) throw {tag: b}; result = [a, b, c]; }
    catch (error) { result = error?.tag ? b : c; }
    yield result;
  }`,
  literal: 'function* run(input = {}) { yield input; }',
  body: 'function* run(input) { const {a, b, c} = input; yield [a, b, c]; }',
};
const formalKeys = {
  defaulted: ['a', 'b', 'c'],
  required: ['a', 'b-b', '__proto__'],
  multiple: ['a', 'b', 'c'],
  async: ['a', 'b', 'c'],
  bodyTemporary: ['a', 'b', 'c'],
  literal: [],
  body: [],
};

function checkFormalPositions(out, record, keys) {
  const source = readFileSync(join(out, record.source));
  const {positions} = JSON.parse(readFileSync(join(out, record.method_positions)));
  const body = source.indexOf(') {');
  assert.ok(body >= 0);
  const fields = new Map();
  for (const {begin: [start], end: [finish], pc, method, origin_kind: origin} of positions) {
    if (origin !== 'instruction' || start >= finish || finish > body) continue;
    const field = /^(?:"([^"]+)"|([\w$]+)): [\w$]+$/.exec(source.subarray(start, finish).toString());
    if (field && !fields.has(start)) fields.set(start, {key: field[1] ?? field[2], pc, method});
  }
  const ordered = [...fields].sort(([a], [b]) => a - b).map(([, field]) => field);
  assert.deepEqual(ordered.map(field => field.key), keys, out);
  for (let i = 1; i < ordered.length; ++i) {
    assert.equal(ordered[i].method, ordered[0].method);
    assert.ok(ordered[i - 1].pc < ordered[i].pc, out);
  }
}

async function observe(run, input, fault) {
  const events = [];
  const marker = new Error('getter');
  const object = Object.create(null);
  for (const [name, value] of Object.entries({a: 1, b: 2, c: 3, 'b-b': 4, ['__proto__']: 5})) {
    Object.defineProperty(object, name, {get() {
      events.push(name);
      if (name === fault) throw marker;
      return value;
    }});
  }
  const args = input === 'missing' ? [] : input === 'null' ? [null, object] :
    input === 'undefined' ? [undefined, object] : [object, object];
  let iterator;
  const thrown = error => error === marker ? 'getter' : error.name;
  try { iterator = run(...args); }
  catch (error) { return {length: run.length, events, at: 'invocation', error: thrown(error)}; }
  const native = Object.getPrototypeOf(iterator) === run.prototype;
  events.push('returned');
  try {
    const result = await iterator.next();
    const value = result.value === object ? 'original object' : result.value;
    return {length: run.length, native, events, value, done: result.done};
  } catch (error) {
    return {length: run.length, native, events, at: 'resume', error: thrown(error)};
  }
}

const root = mkdtempSync(join(tmpdir(), 'abcd-generator-formals-'));
let comparisons = 0;
try {
  for (const [name, definition] of Object.entries(cases)) {
    const text = `export ${definition}\n`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(text));
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const out = join(root, `${name}-${api}-O${level}`);
      const source = `${out}.js`, abc = `${out}.abc`;
      writeFileSync(source, text);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json')));
      const record = records.find(item => item.source_status !== 2);
      assert.ok(record?.source_complete, `${out} ${JSON.stringify(record?.source_failure ?? record?.source_printing)}`);
      checkFormalPositions(out, record, formalKeys[name]);
      const {run} = await import(pathToFileURL(join(out, record.source)));
      for (const input of ['missing', 'supplied', 'undefined', 'null']) {
        for (const fault of [undefined, 'a', 'b', 'c', 'b-b', '__proto__']) {
          assert.deepEqual(await observe(run, input, fault), await observe(original, input, fault),
            `${name}/${api}/O${level}/${input}/${fault}`);
          ++comparisons;
        }
      }
      if (name === 'literal') {
        const first = (await run().next()).value;
        assert.notEqual(first, (await run().next()).value);
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(`Generator formal bindings: ${comparisons} behavior comparisons passed`);
