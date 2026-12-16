// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-literal-selection-order-'));

const fields = `count: Number(state.element?.count) || 0, id: state.element?.id,
  essential: state.marker, title: state.choose() ? state.element?.left : state.element?.right`;
const fixtures = {
  buffered: `return {yes: !!state.element?.yes, ${fields},
    match: state.filter ? {...state.element, key: state.element?.suffix} : null, end: state.element?.end};`,
  doubleTruth: `return {yes: !!state.element?.yes ? true : false, ${fields}, end: state.element?.end};`,
};
const childFixtures = {
  saved: 'tail: [(saved = left.flag ? state.yes() : state.no()), saved, () => saved]',
  iterable: 'tail: [state.first(), ...(left.flag ? state.yes() : state.no()), state.end()]',
  property: 'tail: [(state.first(), state.key = left.flag ? state.yes() : state.no()), state.key]',
};

function childSource(tail) {
  return `export function run(state, left, right, other) {
    return () => {
      let saved;
      const emit = state.emit;
      return emit("view", {
        style: state.style(state.token()),
        kind: "child",
        name: state.label(state.token()),
        payload: {...left, count: left?.count || 0, title: right?.title || "", end: other?.end || ""},
        id: left?.id,
        click: () => state.activate(right),
        ${tail}
      }, state.order);
    };
  }`;
}

function observe(run, available, chooseLeft, filter, fault) {
  const events = [];
  const failure = {};
  const event = (name, result) => {
    events.push(name);
    if (name === fault) throw failure;
    return result;
  };
  const element = {
    get yes() { return event('yes', available === 'truthy' ? 1 : 0); },
    get count() { return event('count', chooseLeft ? '7' : 'bad'); },
    get id() { return event('id', 19); },
    get left() { return event('left', 'a'); },
    get right() { return event('right', 'b'); },
    get suffix() { return event('suffix', 2); },
    get end() { return event('end', 5); },
  };
  const state = {
    get element() { return event('element', available === 'absent' ? null : element); },
    get marker() { return event('marker', true); },
    get filter() { return event('filter', filter); },
    choose() { assert.equal(this, state); return event('choose', chooseLeft); },
  };
  try {
    const result = run(state);
    return {events, result, keys: Object.keys(result)};
  } catch (error) {
    assert.equal(error, failure);
    return {events, thrown: true};
  }
}

const load = async text => (await import(`data:text/javascript,${encodeURIComponent(text)}`)).run;

function recover(label, text, opt) {
  const output = join(directory, label), input = `${output}.mjs`, abc = `${output}.abc`;
  writeFileSync(input, text);
  execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24', `--opt-level=${opt}`,
    `--output=${abc}`, input]);
  execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const record = records.find(row => row.source_status !== 2);
  assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
  return load(readFileSync(join(output, record.source), 'utf8'));
}

function observeChild(run, available, chooseLeft, flag, fault) {
  const events = [];
  const failure = {};
  const event = (name, result) => {
    events.push(name);
    if (name === fault) throw failure;
    return result;
  };
  const left = {get ['__proto__']() { return event('copy', 13); }};
  for (const [name, value] of [['count', chooseLeft ? 7 : 0], ['flag', flag], ['id', 19]]) {
    Object.defineProperty(left, name, {get: () => event(name, value)});
  }
  const right = available === 'absent' ? null : {get title() {
    return event('title', available === 'truthy' ? 'caption' : '');
  }};
  const other = {get end() { return event('detail', 'end'); }};
  let saved;
  const state = {
    get emit() { return event('emit', function (tag, value, order) {
      assert.equal(this, undefined);
      event('call');
      return {tag, value, order};
    }); },
    get order() { return event('order', 11); },
    token() { return event('token', 5); },
    style(token) { return event('style', token + 1); },
    label(token) { return event('label', token + 2); },
    first() { return event('first', 23); },
    yes() { return event('yes', [29]); },
    no() { return event('no', [31]); },
    end() { return event('end', 37); },
    activate(value) { assert.equal(this, state); return event('activate', value === right); },
    get key() { return event('get', saved); },
    set key(value) { saved = event('set', value); },
  };
  try {
    const {tag, value, order} = run(state, left, right, other)();
    const {payload, click, tail, ...fields} = value;
    assert.equal(Object.getPrototypeOf(payload), Object.prototype);
    return {events, tag, order, fields, payload: Object.getOwnPropertyDescriptors(payload),
      keys: Object.keys(payload), click: click(), tail: tail.map(item => typeof item === 'function' ? item() : item)};
  } catch (error) {
    assert.equal(error, failure);
    return {events, thrown: true};
  }
}

async function checkRetainedSpreadPredicates() {
  const predicates = {
    disjunction: 'state.left === 1 || state.right === 2',
    conjunction: 'state.left === 1 && state.right === 2',
    choice: 'state.left === 1 ? state.right === 2 : state.other === 3',
  };
  const observeSpread = async (run, left, right, other, fault) => {
    const events = [];
    const failure = {};
    const event = (name, value) => {
      events.push(name);
      if (name === fault) throw failure;
      return value;
    };
    const state = {
      start() { event('start'); },
      get left() { return event('left', left); },
      get right() { return event('right', right); },
      get other() { return event('other', other); },
      get next() { return event('next', {get value() { return event('value', 'field'); }}); },
      handle(error) { assert.equal(error, failure); return event('catch', 'recovered'); },
    };
    const result = await run(state);
    return {events, fields: Object.getOwnPropertyDescriptors(result)};
  };
  for (const [name, predicate] of Object.entries(predicates)) {
    for (const async of [false, true]) {
      const text = `export ${async ? 'async ' : ''}function run(state) {
        try {
          ${async ? 'await ' : ''}state.start();
          const enabled = ${predicate};
          return {status: 1, ...(enabled && {code: 2, description: state.next.value})};
        } catch (error) {
          return {recovery: state.handle(error)};
        }
      }`;
      const before = await load(text);
      for (const opt of [0, 1, 2]) {
        const label = `retained-${name}-${async ? 'async' : 'sync'}-O${opt}`;
        const after = await recover(label, text, opt);
        for (const left of [0, 1]) for (const right of [0, 2]) for (const other of [0, 3]) {
          // A false arm must not read the field. Both arms keep the original
          // short circuit, getter order and exception dispatch.
          for (const fault of ['', 'start', 'left', 'right', 'other', 'next', 'value']) {
            assert.deepEqual(await observeSpread(after, left, right, other, fault),
              await observeSpread(before, left, right, other, fault), `${label}/${left}/${right}/${other}/${fault}`);
          }
        }
      }
    }
  }
}

async function checkLinearFieldPrefixes() {
  const fields = {
    buffered: '{flag: true, y: (left.mode === right.mode, 3), z: left.after}',
    late: '{y: (left.mode === right.mode, left.after)}',
    nested: '{config: {y: (left.mode === right.mode, 3)}}',
    siblings: '{x: (left.mode, right.mode), y: (right.mode, left.after)}',
    retained: '{z: prior, y: (left.mode === right.mode, 3)}',
  };
  const observe = (run, matches, fault) => {
    const events = [];
    const marker = {};
    const event = (name, value) => {
      events.push(name);
      if (name === fault) throw marker;
      return value;
    };
    const target = {get move() {
      return event('lookup', function (argument) {
        assert.equal(this, target);
        return event('call', argument);
      });
    }};
    const left = {
      get before() { return event('before', 7); },
      get mode() {
        // A second lookup after argument evaluation must be observable.
        Object.defineProperty(target, 'move', {configurable: true, get() { assert.fail('lookup moved'); }});
        return event('left', 11);
      },
      get after() { return event('after', 23); },
    };
    const right = {get mode() { return event('right', matches ? 11 : 13); }};
    try {
      const value = run(target, left, right);
      return {events, value, fields: Object.keys(value)};
    } catch (error) {
      assert.equal(error, marker);
      return {events, threw: true};
    }
  };
  for (const [name, argument] of Object.entries(fields)) {
    const prior = name === 'retained' ? 'const prior = left.before;' : '';
    const text = `export function run(target, left, right) { ${prior} return target.move(${argument}); }`;
    const before = await load(text);
    for (const opt of [0, 1, 2]) {
      const label = `linear-field-${name}-O${opt}`;
      const after = await recover(label, text, opt);
      for (const matches of [false, true]) {
        for (const fault of ['', 'before', 'lookup', 'left', 'right', 'after', 'call']) {
          assert.deepEqual(observe(after, matches, fault), observe(before, matches, fault), `${label}/${matches}/${fault}`);
        }
      }
    }
  }
}

try {
  const ordinaryFaults = ['', 'yes', 'count', 'choose', 'left', 'right', 'suffix', 'end'];
  const childFaults = ['', 'emit', 'style', 'copy', 'count', 'title', 'detail', 'flag',
    'yes', 'no', 'set', 'end', 'order'];
  const cases = [
    ...Object.entries(fixtures).map(([name, body]) =>
      [name, `export function run(state) { ${body} }`, observe, ordinaryFaults]),
    ...Object.entries(childFixtures).map(([name, tail]) => [name, childSource(tail), observeChild, childFaults]),
  ];
  for (const [name, text, trace, faults] of cases) {
    const before = await load(text);
    for (const opt of [0, 1, 2]) {
      const label = `${name}-O${opt}`;
      const after = await recover(label, text, opt);
      for (const available of ['absent', 'falsy', 'truthy']) {
        for (const chooseLeft of [false, true]) for (const filter of [false, true]) {
          for (const fault of faults) {
            assert.deepEqual(trace(after, available, chooseLeft, filter, fault),
              trace(before, available, chooseLeft, filter, fault), `${label}/${available}/${chooseLeft}/${filter}/${fault}`);
          }
        }
      }
    }
  }
  await checkRetainedSpreadPredicates();
  await checkLinearFieldPrefixes();
} finally {
  rmSync(directory, {recursive: true, force: true});
}
