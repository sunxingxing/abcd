// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(process.cwd(), 'abcd-terminal-close-frame-'));
const load = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
const body = `
  for (const row of left) {
    const other = right.find(value => value.id === row.id);
    if (!other) return true;
    if (row.status !== other.status) return true;
  }
  return false;
`;
const source = `export class Subject { test(left, right) { ${body} } }`;
const observed = `export class Subject {
  test(left, right, observe) { try { ${body} } catch (error) { observe(error); throw error; } }
}`;
const observedClosure = isAsync => `let tag = 'initial';
  export function setTag(value) { tag = value; }
  export ${isAsync ? 'async ' : ''}function test(left, right, observe) {
    try { ${body} } catch (error) { observe(tag, error); }
  }`;
const otherSlot = `let earlier = 'earlier';
  export function readEarlier() { return earlier; }
  ${observedClosure(false)}`;
const caughtLoop = (items, result) => `for (const row of ${items}) {
  try {
    const other = right.find(value => value.id === row.id);
    if (!other) return ${result};
  } catch (error) { observe(error, row); }
}`;
const independentHandlers = `export class Subject {
  test(left, second, right, observe) {
    ${caughtLoop('left', 1)}
    ${caughtLoop('second', 2)}
    return 0;
  }
}`;

function exportRecord(name, text, api, level) {
  const input = join(directory, name + '.js');
  const out = join(directory, `${name}-${api}-O${level}`);
  writeFileSync(input, text);
  execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
    `--opt-level=${level}`, `--output=${out}.abc`, input]);
  execFileSync(engine, [`${out}.abc`, out, '--debug-artifacts', '--workers', '8']);
  const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
  const record = records.find(r => r.source_status !== 2);
  assert.ok(record);
  return {out, record};
}

async function trace(invoke, mode, mismatch) {
  const events = [], bodyError = {}, closeError = {};
  const row = {id: 'match', status: 1};
  let visits = 0;
  const iterator = {
    next() {
      events.push('next');
      return visits++ ? {done: true} : {done: false, value: row};
    },
    get return() {
      events.push('get return');
      if (mode === 'getter' || mode === 'both') throw closeError;
      if (mode === 'absent') return null;
      if (mode === 'noncallable') return 2;
      return function () {
        assert.equal(this, iterator);
        events.push('call return');
        if (mode === 'call') throw closeError;
        return mode === 'primitive' ? 1 : {};
      };
    },
  };
  const left = {[Symbol.iterator]() { events.push('iterator'); return iterator; }};
  const right = {find(callback) {
    events.push('find');
    if (mode === 'body' || mode === 'both') throw bodyError;
    assert.equal(callback(row), true);
    assert.equal(callback({id: 'other'}), false);
    if (mode === 'exhausted') return row;
    return mismatch ? {status: 0} : undefined;
  }};
  try {
    const result = await invoke(left, right, (tag, caught) => {
      events.push(['observe', tag, caught === bodyError ? 'body' : caught === closeError ? 'close' : caught.name]);
    });
    return {result, events};
  } catch (error) {
    return {error: error === bodyError ? 'body' : error === closeError ? 'close' : error.name, events};
  }
}

function traceIndependentHandlers(Subject, modes) {
  const events = [];
  const sentinel = {};
  const items = modes.map((_, id) => ({
    [Symbol.iterator]() {
      let started = false;
      return {
        next() {
          events.push(['next', id]);
          if (started) return {done: true};
          started = true;
          return {done: false, value: {id}};
        },
        return() {
          events.push(['close', id]);
          return {};
        },
      };
    },
  }));
  const right = {find(matches) {
    const id = modes.findIndex((_, id) => matches({id}));
    assert.notEqual(id, -1);
    events.push(['find', id]);
    if (modes[id] === 'throw') throw sentinel;
    return modes[id] === 'miss' ? undefined : {id};
  }};
  const result = new Subject().test(...items, right, (error, row) => {
    assert.equal(error, sentinel);
    events.push(['caught', row.id]);
  });
  return {result, events};
}

let comparisons = 0;
let closureComparisons = 0;
let handlerComparisons = 0;
try {
  const original = (await load(source)).Subject;
  for (const api of [18, 24]) for (const level of [0, 2]) {
    const {out, record} = exportRecord('terminal', source, api, level);
    assert.equal(record.source_complete, true, JSON.stringify(record));
    assert.equal(record.source_conditional_bindings, undefined);
    const recovered = (await load(readFileSync(join(out, record.source), 'utf8'))).Subject;
    for (const mismatch of [false, true]) {
      for (const mode of ['exhausted', 'object', 'absent', 'noncallable', 'getter', 'call', 'primitive', 'body', 'both']) {
        const actual = await trace((left, right) => new recovered().test(left, right), mode, mismatch);
        const expected = await trace((left, right) => new original().test(left, right), mode, mismatch);
        assert.deepEqual(actual, expected, `${api} O${level} ${mode}`);
        ++comparisons;
      }
    }
    const counterexample = exportRecord('observer', observed, api, level).record;
    assert.equal(counterexample.source_complete, false, JSON.stringify(counterexample));
    assert.ok(counterexample.source_conditional_bindings?.length, JSON.stringify(counterexample));
    for (const isAsync of [false, true]) {
      const text = observedClosure(isAsync);
      const name = isAsync ? 'closure-async' : 'closure-sync';
      const {out, record} = exportRecord(name, text, api, level);
      assert.equal(record.source_complete, true, JSON.stringify(record));
      assert.equal(record.source_language, 'arkts');
      assert.equal(record.source_conditional_bindings, undefined);
      const published = join(out, record.source);
      const content = readFileSync(published, 'utf8');
      assert.match(content, /\? function\(\) \{ "use sendable"; \}\.constructor : /);
      execFileSync(compiler, ['--extension=ts', '--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${out}.recompiled.abc`, published]);
      const originalClosure = await load(text);
      const recoveredClosure = await load(content);
      originalClosure.setTag('changed');
      recoveredClosure.setTag('changed');
      for (const mode of ['exhausted', 'object', 'absent', 'body', 'both']) {
        const expected = await trace(originalClosure.test, mode, true);
        const actual = await trace(recoveredClosure.test, mode, true);
        assert.deepEqual(actual, expected, `${api} O${level} ${name} ${mode}`);
        if (mode === 'body' || mode === 'both') assert.deepEqual(actual.events.at(-1), ['observe', 'changed', 'body']);
        ++closureComparisons;
      }
    }
    const alternateSlot = exportRecord('other-slot', otherSlot, api, level).record;
    assert.equal(alternateSlot.source_complete, false, JSON.stringify(alternateSlot));
    const [conditional, ...extra] = alternateSlot.source_conditional_bindings ?? [];
    assert.ok(conditional && !extra.length && conditional.frame_binding_candidates > 0);
    assert.ok(conditional.frame_close_arrivals.some(row => row.kind === 'close_failure'));
    assert.ok(conditional.frame_entry_access_pc > conditional.pc);
  }
  const independent = (await load(independentHandlers)).Subject;
  for (const level of [0, 2]) {
    const name = 'independent-handlers';
    const {out, record} = exportRecord(name, independentHandlers, 18, level);
    assert.equal(record.source_complete, false);
    assert.ok(record.approximate_source && record.source_approximate && !record.source && !record.source_omitted_members);
    const [conditional, ...extra] = record.source_conditional_bindings ?? [];
    assert.ok(conditional && !extra.length);
    assert.ok(conditional.frame_entry_access_pc > conditional.pc);
    assert.ok(conditional.frame_close_arrivals.filter(row => row.kind === 'close_failure').length >= 4);
    const content = readFileSync(join(out, record.approximate_source), 'utf8');
    assert.match(content, /APPROXIMATE/);
    assert.equal(conditional.approximation_read_pc, conditional.frame_entry_access_pc);
    const recovered = (await load(content)).Subject;
    for (const a of ['match', 'miss', 'throw']) for (const b of ['match', 'miss', 'throw']) {
      const modes = [a, b];
      assert.deepEqual(traceIndependentHandlers(recovered, modes), traceIndependentHandlers(independent, modes),
        `${name} O${level} ${modes}`);
      ++handlerComparisons;
    }
  }
  console.log(`${comparisons} terminal-close and ${closureComparisons} checked closure-path comparisons, ` +
    `${handlerComparisons} independent-handler comparisons, eight complete ArkTS closure outputs, ` +
    'four class observer counterexamples and four unsupported alternate slots');
} finally {
  rmSync(directory, {recursive: true, force: true});
}
