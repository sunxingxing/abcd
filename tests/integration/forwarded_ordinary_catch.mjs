// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {copyFileSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-ordinary-catch-'));
const loop = 'for (const group of groups) for (const value of group.items) visit(value);';
const forward = "try { action('first'); } catch (error) { throw error; }";
const withCatch = 'try { ' + forward + ' } catch (error) { handle(error); }';
const source = `
export function nested(groups, action, visit, handle) {
  try {
    action('first');
    try { return action('second'); } catch (ignored) {}
  } catch (error) { handle(error); throw error; }
}
export async function nestedAwait(groups, action, visit, handle) {
  try {
    await action('first');
    try { return action('second'); } catch {}
  } catch (error) { handle(error); throw error; }
}
export function before(groups, action, visit, handle) { ${withCatch} ${loop} }
export function after(groups, action, visit, handle) { ${loop} ${withCatch} }
export function inCatch(groups, action, visit, handle) {
  try { ${forward} } catch (error) { ${loop} handle(error); }
}
export function snapshot(groups, action, visit, handle) {
  ${loop}
  let stage = 1;
  try {
    ${forward}
    stage = 2;
    action('second');
  } catch (error) { handle(error, stage); }
}
export function chain(groups, action, visit, handle) {
  ${loop}
  let stage = 1;
  try {
    try { ${forward} } catch (error) { throw error; }
    stage = 2;
    action('second');
  } catch (error) { handle(error, stage); }
}
export async function resumed(groups, action, visit, handle) {
  ${loop}
  try {
    try { await action('first'); } catch (error) { throw error; }
  } catch (error) { handle(error); }
}`;

async function observe(fn, form, failsAt, fault, empty) {
  const events = [];
  const actionError = Error('action');
  const error = Error('injected');
  function event(name) {
    events.push(name);
    if (name === fault) throw error;
  }
  function action(name) {
    events.push(name);
    if (form === 'resumed' || (form === 'nestedAwait' && name === 'first')) return Promise.resolve().then(() => {
      event('resume');
      if (name === failsAt) throw actionError;
    });
    if (name === failsAt) throw actionError;
  }
  const groups = empty ? [] : [{
    get items() {
      event('items');
      return {
        [Symbol.iterator]() {
          let index = 0;
          return {
            next() { event('next'); return {done: index === 2, value: ++index}; },
            return() { event('close'); return {}; },
          };
        },
      };
    },
  }];
  function handle(caught, stage) {
    assert.equal(caught, actionError);
    events.push(['caught', stage]);
    event('handle');
  }
  try {
    await fn(groups, action, value => event('visit ' + value), handle);
    return events;
  } catch (caught) {
    if ((form === 'nested' || form === 'nestedAwait') && failsAt === 'first' && fault !== 'handle') {
      assert.equal(caught, actionError);
      return [...events, 'outer rethrow'];
    }
    assert.equal(caught, error);
    return [...events, 'escaped'];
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
    execFileSync(engine, [abc, out, '--value-source', '--workers', '8']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json')));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record?.source_failure));
    const emitted = out + '.mjs';
    copyFileSync(join(out, record.source), emitted);
    const actual = await import(pathToFileURL(emitted));
    let cases = 0;
    for (const form of Object.keys(expected)) for (const empty of [false, true]) {
      for (const action of [undefined, 'first', 'second']) {
        for (const fault of [undefined, 'items', 'next', 'visit 1', 'visit 2', 'handle']) {
          assert.deepEqual(await observe(actual[form], form, action, fault, empty),
            await observe(expected[form], form, action, fault, empty),
            `O${level}/${form}/${action}/${fault}/${empty}`);
          ++cases;
        }
      }
    }
    console.log(`O${level}: ${cases} handler and snapshot comparisons`);
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
