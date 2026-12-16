// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, fixture] = process.argv.slice(2);
const manifest = JSON.parse(readFileSync(join(fixture, 'manifest.json')));
for (const [file, expected] of Object.entries(manifest.hashes)) {
  const actual = createHash('sha256').update(readFileSync(join(fixture, file))).digest('hex');
  assert.equal(actual, expected, file);
}
const oracle = await import(`data:text/javascript;base64,${readFileSync(join(fixture, 'calls.js')).toString('base64')}`);

const thrown = new RangeError('fixture');
function observe(fn, old, next, mode, replace) {
  const trace = [];
  const step = event => {
    trace.push(event);
    if (event === mode) throw thrown;
  };
  const errorKind = error => [error === thrown, error.constructor.name];
  const savedIdentity = value => [Object.is(value, old), Object.is(value, next)];
  const target = {};
  Object.defineProperty(target, 'field', {configurable: true, get() {
    step('getter');
    if (mode === 'noncallable') return 42;
    return function(argument, saved) {
      trace.push([this === target, Object.getPrototypeOf(argument) === Object.prototype,
        Object.getOwnPropertyDescriptors(argument), ...savedIdentity(saved)]);
      step('invoke');
    };
  }});
  let reads = 0;
  const first = () => {
    step(`read-${++reads}`);
    if (replace) Object.defineProperty(target, 'field', {configurable: true, value() { step('replacement'); }});
    return reads;
  };
  const init = () => { step('initialize'); return old; };
  const make = () => { step('make'); return next; };
  try {
    const result = fn(init, target, first, make);
    if (Array.isArray(result)) return {trace, caught: errorKind(result[0]), saved: savedIdentity(result[1])};
    return {trace, saved: savedIdentity(result)};
  } catch (error) {
    return {trace, caller: errorKind(error)};
  }
}

const temporary = mkdtempSync(join(tmpdir(), 'abcd-result-saved-literals-'));
let checks = 0;
try {
  for (const opt of [0, 1, 2]) {
    const output = join(temporary, `opt-${opt}`);
    execFileSync(engine, [join(fixture, `calls-o${opt}.abc`), output, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
    const record = records.find(record => record.planned_source?.endsWith('/result_saved_literals.mjs'));
    assert.ok(record?.source_complete && record.source, JSON.stringify(record?.source_failure));
    const source = join(output, record.source);
    execFileSync(process.execPath, ['--check', source]);
    const emitted = await import(pathToFileURL(source).href);
    for (const name of ['objectArgument', 'nestedArray']) {
      assert.equal(typeof emitted[name], 'function');
      const values = [undefined, -0, 0, {kind: 'saved'}, Symbol('saved')];
      for (const old of values) for (const next of values) for (const replace of [false, true]) {
        for (const mode of ['normal', 'initialize', 'getter', 'read-1', 'read-2', 'make', 'invoke', 'noncallable']) {
          assert.deepEqual(observe(emitted[name], old, next, mode, replace),
            observe(oracle[name], old, next, mode, replace), `${name}, O${opt}, ${mode}, replace=${replace}`);
          ++checks;
        }
      }
    }
  }
} finally {
  rmSync(temporary, {recursive: true, force: true});
}
console.log(`${checks} comparisons of result-saved member calls with literal arguments`);
