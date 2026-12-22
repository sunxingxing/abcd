// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {copyFileSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(process.cwd(), 'abcd-literal-spread-'));
const source = `
export function updateSpread(make) {
  return make.send(1, {x: make.value, count: ++make.count, ...make.extra});
}
export function updateBetweenSpreads(make) {
  return make.send(1, {...make.valueSource, count: ++make.count, ...make.extra});
}
export function readSpread(make) {
  return make.send(1, {x: make.value, count: make.count, ...make.extra});
}
export function spreadPrefix(make) {
  return {...make.base, first: make.value, last: (make(3, true), 7)};
}
export function selectedSpreadPrefix(make) {
  return {...make.base, first: make?.value, last: (make(3, true), make(4, true), 7)};
}
export function conditionalSpreadPrefix(make) {
  return {...make.base, choice: make.pick ? make(3, true) : 8, last: (make(4, true), 7)};
}
export function namedSpreadChoice(make) {
  return {...make.base, url: (make.pick ? "" : (make.config?.path ?? "fallback")) + make.tail};
}
function target(a, b, c, d, e, f) {
  return [this === undefined, a, b, c, d, e, f];
}
export function directCallInLoop(make) {
  const result = [];
  for (const slot of [3, 15]) {
    result.push(target(make.value, slot === 3 ? 4000 : 4001, make.tail - 15, slot, "title",
      "before" + (slot === 3 ? "A" : "B") + make.tail));
  }
  return result;
}
export function spreadObjectChoice(make) {
  function append() {
    let result = [...make(1)];
    for (const slot of [200, 300]) {
      result = [...result, {slot, name: slot === current ? make(3, true) : make(4, true)}];
    }
    return result;
  }
  const current = make.pick ? 200 : 300;
  return append();
}
export function savedChoice(make) {
  const prior = make.pick ? make(3, true) : null;
  return {...make.base, ...(prior ? {item: prior} : null)};
}
export function copiedChoice(make) {
  const prior = make.pick ? make(3, true) : null;
  const copy = prior;
  return {...make.base, middle: make(4, true), ...(copy ? {item: copy} : null)};
}
export function lateChoice(make) {
  return {...make.base, ...(make.pick ? {item: make(3, true)} : null)};
}
export function plain(make) {
  return {first: [...make(1)], second: [0, ...make(2), 9]};
}
export function nested(make) {
  return {inner: {flag: true, first: [...make(1)], second: [...make(2)]}, tail: [...make(3)]};
}
export function consecutive(make) {
  const first = {flag: true, items: [...make(1)]};
  const second = {flag: false, items: [...make(2)]};
  return first.items.concat(second.items);
}
export function caught(make, handle) {
  try { return {x: [...make(1), ...make(2)], y: [...make(3)]}; }
  catch (error) { return handle(error); }
}
export async function awaited(make) {
  return {first: [...await make(1)], second: [...await make(2)]};
}
export function alternating(make) {
  return {
    title: make(1, true),
    items: [...make(2), {inner: [{value: make(3, true)}]},
      {inner: [...make(4), {value: make(5, true)}]}],
    tail: make(6, true),
  };
}
export function alternatingCaught(make, handle) {
  try {
    return {
      items: [...make(1), {inner: [{value: make.value}]}],
      tail: make.tail,
    };
  } catch (error) {
    return handle(error);
  }
}
export function sharedEntry(make) {
  const shared = {value: make(1, true)};
  const item = {inner: [shared, {value: make(3, true)}]};
  const result = {items: [...make(2), item], tail: shared};
  return [result.tail === item.inner[0], result];
}
export function retainedPrefix(make) {
  return {
    items: [
      make(1, true),
      {inner: [{value: make.pick ? make(3, true) : make(4, true), tail: make(5, true)}]},
      make(6, true),
      ...make(7),
      {value: make(8, true)},
    ],
    tail: make(9, true),
  };
}
class Entry {
  constructor(options, items) { this.options = options; this.items = items; }
}
class SpreadBase {
  constructor(make, id) { make(id, true); this.make = make; }
  first() { return this.make(2); }
  second() { return this.make(3); }
  tail() { return this.make(4); }
  consume(result) { this.make(5, true); this.result = result; }
}
class DerivedSpread extends SpreadBase {
  constructor(make) {
    super(make, 1);
    this.consume([new Entry({key: "one", order: 7}, [...this.first(), ...this.second()]), ...this.tail()]);
  }
}
class BranchDerivedSpread extends SpreadBase {
  constructor(make, handle, pick) {
    if (pick) super(make, 1); else super(make, 6);
    try {
      this.consume([new Entry({key: "two", order: 7}, [...this.first(), ...this.second()]), ...this.tail()]);
    } catch (error) {
      this.result = handle(error);
    }
  }
}
export function derivedSpread(make) { return new DerivedSpread(make).result; }
export function branchDerivedSpread(make, handle, pick) {
  return new BranchDerivedSpread(make, handle, pick).result;
}`;

async function observe(fn, form, failingOperand, fault, length, pick) {
  const events = [];
  const failure = fault ? new Error('fault-' + fault) : null;
  function step(id, phase) {
    events.push([id, phase]);
    if (id === failingOperand && phase === fault) throw failure;
  }
  function iterable(id) {
    return {
      get [Symbol.iterator]() {
        step(id, 'lookup');
        return () => {
          step(id, 'iterator');
          let index = 0;
          return {
            next() {
              step(id, 'next');
              return {
                get done() { step(id, 'done'); return index === length; },
                get value() { step(id, 'value'); return id * 10 + index++; },
              };
            },
            return() { step(id, 'close'); return {}; },
          };
        };
      },
    };
  }
  function make(id, field) {
    if (field) { step(id, 'field'); return id * 100; }
    step(id, 'call');
    if (form !== 'awaited') return iterable(id);
    return Promise.resolve().then(() => { step(id, 'resume'); return iterable(id); });
  }
  let count = 0;
  Object.defineProperties(make, {
    send: {get() {
      step(1, 'field');
      return function (key, object) {
        step(6, 'field');
        return [this === make, key, object, count];
      };
    }},
    count: {
      get() { step(3, 'field'); return count; },
      set(value) { step(4, 'field'); count = value; },
    },
    valueSource: {value: {get first() { step(2, 'field'); return 10; }}},
    extra: {value: {get x() { step(5, 'field'); return count; }}},
    base: {value: {get first() { step(1, 'field'); return 10; }}},
    value: {get() { step(2, 'field'); return 200; }},
    tail: {get() { step(3, 'field'); return 300; }},
    config: {get() {
      step(4, 'field');
      if (!length) return undefined;
      return {get path() { step(5, 'field'); return length === 1 ? null : 'path'; }};
    }},
    pick: {get() { step(2, 'field'); return pick; }},
  });
  function handle(error) {
    events.push(['catch', error.message, error === failure]);
    return {caught: error.message};
  }
  try {
    const result = await fn(make, handle, pick);
    // Serialization retains insertion order for the non-index object fields.
    return {value: JSON.stringify(result), events};
  } catch (error) {
    return {error: error.name, message: error.message, sameError: error === failure, events};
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
    execFileSync(engine, [abc, out, '--value-source', '--debug-artifacts', '--workers', '8']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json')));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record?.source_failure));
    const emitted = out + '.mjs';
    copyFileSync(join(out, record.source), emitted);
    const actual = await import(pathToFileURL(emitted));
    let cases = 0;
    const traces = {
      updateSpread: Array(6).fill('field'),
      updateBetweenSpreads: Array(6).fill('field'),
      readSpread: Array(6).fill('field'),
      spreadPrefix: ['field', 'field', 'field'],
      selectedSpreadPrefix: ['field', 'field', 'field', 'field'],
      conditionalSpreadPrefix: ['field', 'field', 'field', 'field'],
      directCallInLoop: Array(3).fill('field'),
      spreadObjectChoice: ['spread', 'field', 'field', 'field'],
      namedSpreadChoice: Array(5).fill('field'),
      savedChoice: ['field', 'field', 'field'],
      copiedChoice: ['field', 'field', 'field', 'field'],
      lateChoice: ['field', 'field', 'field'],
      plain: ['spread', 'spread'],
      nested: ['spread', 'spread', 'spread'],
      consecutive: ['spread', 'spread'],
      caught: ['spread', 'spread', 'spread'],
      awaited: ['spread', 'spread'],
      alternating: ['field', 'spread', 'field', 'spread', 'field', 'field'],
      alternatingCaught: ['spread', 'field', 'field'],
      sharedEntry: ['field', 'spread', 'field'],
      retainedPrefix: ['field', 'field', 'field', 'field', 'field', 'field', 'spread', 'field', 'field'],
      derivedSpread: ['field', 'spread', 'spread', 'spread', 'field'],
      branchDerivedSpread: ['field', 'spread', 'spread', 'spread', 'field', 'field'],
    };
    for (const [form, operands] of Object.entries(traces)) {
      const faults = operands.flatMap((operand, index) => {
        const phases = operand === 'field' ? ['field'] : ['call', 'lookup', 'iterator', 'next', 'done', 'value'];
        if (form === 'awaited') phases.push('resume');
        return phases.map(phase => [index + 1, phase]);
      });
      for (const length of [0, 1, 3]) {
        for (const [id, fault] of [[0, undefined], ...faults]) {
          for (const pick of form.endsWith('Choice') || form === 'conditionalSpreadPrefix' || form === 'retainedPrefix' || form === 'branchDerivedSpread' ? [false, true] : [false]) {
            assert.deepEqual(await observe(actual[form], form, id, fault, length, pick),
              await observe(expected[form], form, id, fault, length, pick),
              `O${level}/${form}/${id}/${fault}/${length}/${pick}`);
            ++cases;
          }
        }
      }
    }
    console.log(`O${level}: ${cases} execution comparisons`);
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
