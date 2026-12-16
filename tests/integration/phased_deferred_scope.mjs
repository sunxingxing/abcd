// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-phased-deferred-scope-'));

const body = (escape, guarded) => `
  function read() { return value; }
  function write(next) { value = next; return true; }
  ${escape ? 'state.retain(read, write);' : ''}
  if (!state.open(mode)) return;
  const text = state.read();
  let value = "";
  ${guarded ? 'try { state.parse(text, read, write); } catch (error) { state.caught(error); }'
    : 'state.parse(text, read, write);'}
`;
const branchRead = (prefix = '') => `export function run(mode, state) {
    ${prefix}
    exit: {
      if (mode) {
        state.retain(() => value, next => { value = next; return true; });
        let value = state.read();
        if (state.open(mode)) return value;
        return state.open(value);
      }
      try { if (state.open(mode)) break exit; } catch (error) { state.caught(error); }
      return 9;
    }
    return 0;
  }`;
const joinRead = (prefix = '') => `export function run(mode, state) {
    ${prefix}
    exit: {
      try { if (state.open(mode)) break exit; } catch (error) { state.caught(error); }
      if (mode) return 9;
      state.retain(() => value, next => { value = next; return true; });
      let value = state.read();
      if (!state.open(mode)) return value;
      return state.open(value);
    }
    return 0;
  }`;
const iteratorDeferred = (loop) => `export function run(mode, state) {
    state.retain(() => value, next => { value = next; });
    ${loop}
    if (!state.stop(mode)) return 9;
    let value = state.read();
    return value;
  }`;
const fixtures = {
  method: `export class Parser { static run(mode, state) { ${body(false, true)} } }`,
  function: `export function run(mode, state) { ${body(false, true)} }`,
  escaping: `export function run(mode, state) { ${body(true, true)} }`,
  plain: `export function run(mode, state) { ${body(true, false)} }`,
  branchRead: branchRead(),
  joinRead: joinRead(),
  iterationRead: branchRead('for (const item of state.items(mode)) { if (state.open(item)) break; }'),
  loopRead: joinRead('for (let i = 0; i < 2; ++i) state.open(i);'),
  deferredAfterExhaustion: iteratorDeferred('for (const item of state.items(mode)) state.open(item);'),
  deferredAfterBreak: iteratorDeferred('for (const item of state.items(mode)) { if (state.open(item)) break; }'),
  deferredAfterReturn: iteratorDeferred('for (const item of state.items(mode)) { if (state.open(item)) return 18; }'),
  protectedCapture: `export function run(mode, state) {
    try {
      state.retain(() => value, next => { value = next; return true; });
    } catch (error) { state.caught(error); }
    if (!state.open(mode)) return;
    let value = state.read();
  }`,
  nestedCapture: `export function run(mode, state) {
    try {
      try {
        state.retain(() => value, next => { value = next; return true; });
      } catch (error) { state.caught(error); }
    } catch (outer) { state.caught(outer); }
    if (!state.open(mode)) return;
    let value = state.read();
  }`,
  handlerCapture: `export function run(mode, state) {
    try { state.open(mode); }
    catch (error) {
      state.retain(() => value, next => { value = next; return true; });
    }
    if (!mode) return;
    let value = state.read();
  }`,
};
async function load(source) {
  const module = await import(`data:text/javascript,${encodeURIComponent(source)}`);
  return module.run ?? module.Parser.run;
}

function observe(run, mode, fault) {
  const events = [], retained = [];
  const marker = {};
  const attempt = call => {
    try { return ['value', call()]; }
    catch (error) {
      if (error === marker) return ['fault'];
      if (error instanceof ReferenceError) return ['tdz'];
      throw error;
    }
  };
  const step = (name, value) => {
    events.push(name);
    if (name === fault) throw marker;
    return value;
  };
  const state = {
    *items(input) {
      try {
        yield input;
        events.push('exhaust');
      } finally {
        step('close');
      }
    },
    retain(read, write) {
      retained.push(read);
      events.push(attempt(read), attempt(() => write('too early')));
      step('retain');
    },
    get open() {
      return step('get open', function (input) {
        assert.equal(this, state);
        return step('open', input);
      });
    },
    read() { return step('read', '<xml>'); },
    stop(input) { return step('stop', input); },
    parse(text, read, write) {
      assert.equal(text, '<xml>');
      events.push(attempt(read));
      assert.equal(write(`tag-${retained.length}`), true);
      retained.push(read);
      step('parse');
    },
    caught(error) {
      assert.equal(error, marker);
      step('caught');
    },
  };
  // Retained closures from separate invocations observe separate bindings.
  const completion = [attempt(() => run(mode, state)), attempt(() => run(true, state))];
  return {events, completion, late: retained.map(attempt)};
}

try {
  let comparisons = 0;
  for (const [name, text] of Object.entries(fixtures)) {
    const before = await load(text);
    for (const opt of [0, 1, 2]) {
      const label = `${name}-O${opt}`, output = join(directory, label);
      const input = `${output}.mjs`, abc = `${output}.abc`;
      writeFileSync(input, text);
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24', `--opt-level=${opt}`,
        `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const after = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const mode of [false, true, 0, 1, null, {}, Symbol('open')]) {
        for (const fault of ['', 'get open', 'open', 'read', 'parse', 'retain', 'close', 'stop']) {
          assert.deepEqual(observe(after, mode, fault), observe(before, mode, fault), `${label}/${String(mode)}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} early returns, throws and deferred capture comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
