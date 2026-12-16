// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-generator-default-captures-'));
const sources = {
  discardedRead: `export function open() {
    return function* run(input, value = (input.first, input.second)) { yield value; };
  }`,
  asyncMember: `export function open() {
    return async function* run(input, tag, value = input.size) { yield value; return tag; };
  }`,
  member: `export function open() {
    return function* run(input, tag, value = input.size) { yield value; return tag; };
  }`,
  selfMember: `export function open() {
    return function* run(input, tag, value = this.size) { yield value; return tag; };
  }`,
  receiver: `export function open() {
    return function* run() {
      const read = () => this;
      yield read();
      return read();
    };
  }`,
  receiverRestRead: `export function open() {
    return function* run(...items) {
      const read = () => this;
      yield items[0];
      return read();
    };
  }`,
  restOnly: `export function open() {
    return function* run(...items) {
      yield items[0];
      return items.length;
    };
  }`,
  receiverRest: `export function open() {
    return function* run(...items) {
      const read = () => this;
      yield* items;
      return read();
    };
  }`,
  snapshot: `export function open() {
    return function* run(tag, fallback = {}) {
      const read = () => tag;
      yield fallback;
      return read();
    };
  }`,
  delegatedSnapshot: `export function open() {
    return function* run(tag, fallback = {}) {
      const read = () => tag;
      yield* [fallback];
      return read();
    };
  }`,
  mutable: `export function open(value) {
    let stored = value;
    return [
      function* run(fallback = stored) { yield fallback; return fallback; },
      next => { stored = next; }
    ];
  }`,
  deferred: `export function open(probe, value) {
    function* run(fallback = stored) {
      try { yield fallback; } catch (error) { return probe.caught(error); }
    }
    probe.early(run);
    let stored = value;
    return run;
  }`,
  multiple: `export function open(left, right) {
    let first = left;
    let second = right;
    return function* run(tag, a = first, b = second) { yield a; yield b; return tag; };
  }`,
  nested: `export function open(value) {
    let stored = value;
    return function inner() { return function* run(fallback = stored) { yield fallback; }; };
  }`,
  reenter: `export function open(value) {
    let stored = value;
    return function* run(fallback = stored) {
      for (;;) yield fallback;
    };
  }`,
  reenterLiteral: `export function open() {
    return function* run(fallback = 3) {
      for (;;) yield fallback;
    };
  }`,
  async: `export function open(value) {
    let stored = value;
    return async function* run(fallback = stored) { yield fallback; };
  }`,
};

async function observe(open, shape, omitted, mutate, inject) {
  const values = {first: {}, second: {}, explicit: {}, tag: {}, thrown: new Error('sentinel')};
  const key = value => Object.keys(values).find(name => values[name] === value) ?? value;
  const events = [];
  const argument = omitted ? undefined : values.explicit;
  async function step(iterator, method = 'next') {
    const {value, done} = await iterator[method](values.thrown);
    events.push([method, key(value), done]);
  }
  if (['member', 'asyncMember', 'selfMember'].includes(shape)) {
    const run = open();
    assert.equal(run.length, 2);
    let current = values.first;
    const source = {
      get size() {
        assert.equal(this, source);
        events.push('get');
        if (mutate) throw values.thrown;
        return current;
      },
    };
    const make = () => run.call(shape === 'selfMember' ? source : null,
      shape === 'selfMember' ? null : source, values.tag, argument);
    if (omitted && mutate) {
      assert.throws(make, error => error === values.thrown);
    } else {
      const cursor = make();
      assert.equal(events.length, omitted ? 1 : 0);
      current = values.second;
      await step(cursor);
      await step(cursor);
    }
    return events;
  }
  let run;
  let update;
  if (shape === 'deferred') {
    const probe = {
      early(generator) {
        assert.throws(() => generator(), ReferenceError);
        assert.throws(() => generator(undefined), ReferenceError);
        const supplied = generator(values.explicit).next();
        assert.equal(supplied.value, values.explicit);
        events.push(['before initialization', supplied.done]);
      },
      caught(error) {
        assert.equal(error, values.thrown);
        events.push(['body handled exception']);
        return values.second;
      },
    };
    run = open(probe, values.first);
  } else if (shape === 'mutable') {
    [run, update] = open(values.first);
  } else if (shape === 'multiple') {
    run = open(values.first, values.second);
  } else if (shape === 'nested') {
    run = open(values.first)();
  } else {
    run = open(values.first);
  }
  if (['receiver', 'receiverRest', 'receiverRestRead', 'restOnly'].includes(shape)) {
    assert.equal(run.length, 0);
    const a = run.call(values.first, argument);
    const b = run.call(mutate ? null : values.second, values.tag);
    await step(a);
    await step(b);
    await step(b);
    await step(a);
    return events;
  }
  if (shape === 'snapshot' || shape === 'delegatedSnapshot') {
    assert.equal(run.length, 1);
    const a = run(values.first, argument);
    const b = run(values.second, argument);
    const first = a.next(), second = b.next();
    assert.equal(first.value === second.value, !omitted);
    events.push(key(first.value), key(second.value));
    await step(b);
    await step(a);
    return events;
  }
  assert.equal(run.length, shape === 'multiple' ? 1 : 0);
  const make = () => shape === 'multiple'
      ? (omitted ? run(values.tag) : run(values.tag, argument, mutate ? values.explicit : undefined))
      : (omitted ? run() : run(argument));
  const cursor = make();
  if (update && mutate) update(values.second);
  await step(cursor);
  await step(cursor, shape === 'deferred' && inject ? 'throw' : 'next');
  await step(cursor);
  await step(make());
  if (shape === 'reenter' || shape === 'reenterLiteral') await step(cursor, 'return');
  return events;
}

let comparisons = 0;
try {
  for (const [shape, source] of Object.entries(sources)) {
    const original = (await import('data:text/javascript,' + encodeURIComponent(source))).open;
    const input = join(root, `${shape}.js`);
    writeFileSync(input, source);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `${shape}-api${api}-O${level}`;
      const out = join(root, label);
      const abc = `${out}.abc`;
      const options = ['--module', '--merge-abc', `--target-api-version=${api}`, `--opt-level=${level}`];
      execFileSync(compiler, [...options, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json')));
      const record = records.find(item => item.source_status !== 2);
      if (shape === 'discardedRead') {
        // A single member default cannot account for both observable reads.
        assert.equal(record?.source_status, 3, label);
        assert.ok(record.source_failure.causes.some(({domain, value}) =>
          domain === 'abcd::source::PhasedParameterError' && value === 3), label);
        continue;
      }
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure ?? record?.source_printing)}`);
      const emitted = join(out, record.source);
      execFileSync(compiler, [...options, `--output=${out}-roundtrip.abc`, emitted]);
      const {open} = await import("data:text/javascript;base64," + readFileSync(emitted).toString("base64"));
      for (const omitted of [true, false]) for (const mutate of [true, false]) {
        for (const inject of shape === 'deferred' ? [true, false] : [false]) {
          assert.deepEqual(await observe(open, shape, omitted, mutate, inject),
            await observe(original, shape, omitted, mutate, inject), `${label}/${omitted}/${mutate}/${inject}`);
          ++comparisons;
        }
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(`${comparisons} generator default-capture comparisons`);
