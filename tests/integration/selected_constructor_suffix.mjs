// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-selected-constructor-suffix-'));
const load = source => import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'));
const classSource = 'export class C { constructor(...args) { globalThis.args = args; } }';
const fixtures = [
  'this.counter++',
  'this.counter--',
  'this[state.key()]++',
];
const sourceFor = (mutation, first, third = 'b') => `
  ${classSource}
  export function run(list, state, value, a, B, runChange, h) {
    const f = () => {
      try {
        this.list?.set(${mutation}, new C(${first}, a, ${third}, false, undefined));
      } catch (e) {
        return e;
      }
    };
    h(f);
    let b = B;
    return f;
  }
`;

async function observe(source, {listMissing, selected, fault, numeric}) {
  const module = await load(source);
  const events = [];
  const marker = {};
  let current = numeric;
  let changeMethod = false;
  const event = (name, result) => {
    events.push(name);
    if (name === fault) throw marker;
    return result;
  };
  const list = {
    get set() {
      const name = changeMethod ? 'replacement set' : 'set';
      return event('lookup set', function(old, instance) {
        assert.equal(this, list);
        assert.ok(instance instanceof module.C);
        event(name);
        events.push(old);
      });
    },
  };
  const receiver = {
    get list() { return event('lookup list', listMissing ? null : list); },
    get counter() {
      const prior = current;
      return event('get counter', {[Symbol.toPrimitive]() { return event('coerce', prior); }});
    },
    set counter(value) { event('set counter'); current = value; },
  };
  const state = {key() { assert.equal(this, state); return event('key', 'counter'); }};
  const value = {get() { assert.equal(this, value); changeMethod = true; return event('selected', 'yes'); }};
  const normalize = result => result === marker ? 'marker' : result instanceof Error ? result.name : result;
  let previous;
  const args = Object.getOwnPropertyDescriptor(globalThis, 'args');
  Object.defineProperty(globalThis, 'args', {
    configurable: true,
    set(values) { event('construct'); events.push(values); },
  });
  try {
    const fn = module.run.call(receiver, null, state, selected ? value : null, 7, 'initialized', false,
      f => { previous = normalize(f()); events.push('initialize binding'); });
    const result = normalize(fn());
    assert.ok(previous === undefined || previous === 'ReferenceError' || previous === 'marker');
    return {events, current, previous, result};
  } finally {
    if (args) Object.defineProperty(globalThis, 'args', args);
    else delete globalThis.args;
  }
}

try {
  const conditional = 'value ? value.get() : undefined';
  for (const [index, mutation] of fixtures.entries()) {
    const original = sourceFor(mutation, conditional);
    for (const opt of [0, 1, 2]) {
      const output = join(directory, `variant-${index}-O${opt}`);
      const input = `${output}.mjs`;
      const abc = `${output}.abc`;
      writeFileSync(input, original);
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `variant ${index} O${opt} ${JSON.stringify(row?.source_failure)}`);
      const emitted = readFileSync(join(output, row.source), 'utf8');
      assert.match(emitted, /new C\(/);
      assert.match(emitted, /(?:\+\+|--), new C\(/);
      for (const listMissing of [false, true]) for (const selected of [false, true])
        for (const numeric of [1, 2n])
          for (const fault of ['', 'lookup set', 'key', 'get counter', 'coerce', 'set counter', 'selected', 'construct', 'set']) {
            const options = {listMissing, selected, fault, numeric};
            assert.deepEqual(await observe(emitted, options), await observe(original, options),
              `variant ${index} O${opt} ${listMissing}/${selected}/${numeric}/${fault}`);
          }
      const options = {selected: true, numeric: 1};
      const expected = await observe(original, options);
      assert.equal(expected.previous, 'ReferenceError');
      assert.notDeepEqual(await observe(sourceFor(mutation, conditional, 'B'), options), expected,
        'Removing the lexical guard changes which events run before initialization');
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
