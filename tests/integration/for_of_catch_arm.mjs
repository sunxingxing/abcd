// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {copyFileSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-for-of-catch-'));
const source = `
export function nested(action, groups, visit) {
  try { return action(); }
  catch (error) {
    for (const group of groups) {
      for (const value of group.items) {
        if (value === 1) continue;
        visit(error, value);
      }
    }
    return error;
  }
}
export function rethrow(action, groups, visit, handle) {
  try {
    try { return action(); }
    catch (error) {
      for (const group of groups) for (const value of group.items) visit(error, value);
      throw error;
    }
  } catch (error) { return handle(error); }
}
export async function resumed(action, groups, visit) {
  try { return await action(); }
  catch (error) {
    for (const group of groups) for (const value of group.items) await visit(error, value);
    return error;
  }
}
export function closures(action, groups, visit) {
  try { return action(); }
  catch (error) {
    const callbacks = [];
    for (const group of groups) for (const value of group.items) callbacks.push(() => visit(error, value));
    return callbacks;
  }
}`;

async function observe(fn, form, initialFailure, empty, fault, closeFault) {
  const events = [];
  const initial = new Error('initial');
  const thrown = new Error('fault');
  const closeError = new Error('close');
  function step(event) {
    events.push(event);
    if (event === fault) throw thrown;
    if (event === closeFault) throw closeError;
  }
  function iterable(name, items) {
    return {
      [Symbol.iterator]() {
        step(name + ' acquire');
        let index = 0;
        return {
          next() {
            step(name + ' next');
            return {
              get done() { step(name + ' done'); return index === items.length; },
              get value() { step(name + ' value'); return items[index++]; },
            };
          },
          get return() {
            step(name + ' close getter');
            return function () { step(name + ' close'); return {}; };
          },
        };
      },
    };
  }
  const groups = iterable('outer', empty ? [] : [
    {get items() { step('items'); return iterable('inner', [1, 2]); }},
    {get items() { step('items'); return iterable('inner', [3]); }},
  ]);
  const describe = value => value === initial ? 'initial' : value === thrown ? 'fault' :
    value === closeError ? 'close' : value;
  function action() {
    step('action');
    if (form === 'resumed') return initialFailure ? Promise.reject(initial) : Promise.resolve(7);
    if (initialFailure) throw initial;
    return 7;
  }
  function visit(error, value) {
    assert.equal(error, initial);
    events.push(['visit', value]);
    step('visit');
    if (form === 'resumed') return Promise.resolve().then(() => step('resume'));
    return value;
  }
  function handle(error) { events.push(['handle', describe(error)]); return describe(error); }
  try {
    const value = await fn(action, groups, visit, handle);
    return {value: Array.isArray(value) ? value.map(callback => callback()) : describe(value), events};
  } catch (error) {
    assert.ok(error === initial || error === thrown || error === closeError, error);
    return {error: describe(error), events};
  }
}

try {
  const input = join(directory, 'input.js');
  const reference = join(directory, 'reference.mjs');
  writeFileSync(input, source);
  writeFileSync(reference, source);
  const expected = await import(pathToFileURL(reference));
  for (const level of [0, 1, 2]) {
    const out = join(directory, 'O' + level);
    const abc = out + '.abc';
    execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=18',
      '--opt-level=' + level, '--output=' + abc, input]);
    execFileSync(engine, [abc, out, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json')));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record?.source_failure));
    const emitted = out + '.mjs';
    copyFileSync(join(out, record.source), emitted);
    const actual = await import(pathToFileURL(emitted));
    let cases = 0;
    for (const form of Object.keys(expected)) {
      const faults = [undefined, 'outer acquire', 'outer next', 'outer done', 'outer value', 'items',
        'inner acquire', 'inner next', 'inner done', 'inner value', 'visit'];
      if (form === 'resumed') faults.push('resume');
      for (const initialFailure of [false, true]) for (const empty of [false, true]) {
        for (const fault of faults) {
          for (const closeFault of [undefined, 'inner close getter', 'inner close', 'outer close getter', 'outer close']) {
            const args = [form, initialFailure, empty, fault, closeFault];
            assert.deepEqual(await observe(actual[form], ...args), await observe(expected[form], ...args),
              `O${level}/${args.join('/')}`);
            ++cases;
          }
        }
      }
    }
    console.log(`O${level}: ${cases} catch and iterator comparisons`);
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
