// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {runInNewContext} from 'node:vm';

const source = execFileSync(process.argv[2], ['--decision-sources'], {encoding: 'utf8'});
const recovered = runInNewContext(source);
assert.equal(recovered.length, 12);
assert.ok(!source.includes('INCOMPLETE') && !source.includes('if (') && !/\bresult\d+\b/.test(source));
assert.ok(!source.includes('.call('));
const counts = [1, 200, 201, 400];
const marker = {};
const error = {};
const hostile = {[Symbol.toPrimitive]() { throw new Error('unexpected coercion'); }};
const values = [undefined, null, false, -0, NaN, 2n, Symbol('truth'), hostile, new Proxy({}, {})];
const reference = (value, count) => {
  let result;
  for (let i = 0; i < count; ++i)
    result = value.items(value.probe && value.other ? value.probe : value.other);
  return result;
};
function execute(fn, count, first, second, options = {}) {
  const trace = [];
  const hits = new Map();
  let other = second;
  const event = (name) => {
    trace.push([name]);
    const hit = (hits.get(name) ?? 0) + 1;
    hits.set(name, hit);
    if (options.throwAt === name && hit === (options.ordinal ?? 1)) throw error;
  };
  const value = {
    get items() {
      event('items');
      if (options.changeAtGetter) other = false;
      const callable = function(arg) {
        event('call'); trace.push(['receiver', this === value]); trace.push(['argument', arg]);
        return marker;
      };
      callable.call = () => { event('call-trap'); throw error; };
      return callable;
    },
    get probe() {
      event('probe');
      return options.changingProbe && hits.get('probe') % 2 === 0 ? false : first;
    },
    get other() { event('other'); return other; },
  };
  let result;
  try { result = fn(value, count); } catch (caught) { result = caught; }
  return {result, trace};
}
function compare(actual, expected) {
  assert.ok(Object.is(actual.result, expected.result));
  assert.equal(actual.trace.length, expected.trace.length);
  for (let i = 0; i < actual.trace.length; ++i) {
    assert.equal(actual.trace[i][0], expected.trace[i][0]);
    assert.equal(actual.trace[i].length, expected.trace[i].length);
    if (actual.trace[i].length === 2) assert.ok(Object.is(actual.trace[i][1], expected.trace[i][1]));
  }
}
let scenarios = 0;
for (let i = 0; i < recovered.length; ++i) {
  const count = counts[i % counts.length];
  assert.equal(recovered[i].length, 1);
  for (const first of values) for (const second of values) {
    compare(execute(recovered[i], count, first, second), execute(reference, count, first, second));
    ++scenarios;
  }
  for (const options of [
    {changingProbe: true}, {changeAtGetter: true},
    ...['items', 'probe', 'other', 'call'].flatMap(throwAt => [{throwAt}, {throwAt, ordinal: 2}]),
  ]) {
    compare(execute(recovered[i], count, hostile, hostile, options), execute(reference, count, hostile, hostile, options));
    ++scenarios;
  }
}
for (const mutated of [
  source.replaceAll(' || ', ' && '),
  source.replaceAll('value.items(', 'value.items.call(value,'),
  source.replaceAll('? value.other : value.probe', '? value.probe : value.probe'),
]) {
  assert.notEqual(mutated, source);
  const [fn] = runInNewContext(mutated); // Every mutation is valid JavaScript.
  let detected = false;
  for (const first of values) for (const second of values) {
    try { compare(execute(fn, 1, first, second), execute(reference, 1, first, second)); }
    catch { detected = true; }
  }
  assert.ok(detected);
}
console.log(`decision selection: ${scenarios} independent getter/receiver/identity/exception scenarios, 3 valid-syntax mutations`);

const recoveredArrays = runInNewContext(execFileSync(process.argv[2], ['--array-decision-sources'], {encoding: 'utf8'}));
assert.equal(recoveredArrays.length, 4);
const arrayReference = ports => [...(ports.first && (ports.observe, ports.second) ? ports.items : [])];
function arrayTrace(run, first, second, fault) {
  const events = [];
  function event(name, result) {
    events.push(name);
    if (fault === name) throw error;
    return result;
  }
  const iterable = {
    [Symbol.iterator]() {
      event('iterator');
      let consumed = false;
      return {next() {
        event('next');
        if (consumed) return {done: true};
        consumed = true;
        return {get value() { return event('value', marker); }, done: false};
      }};
    },
  };
  const ports = {
    get first() { return event('first', first); },
    get observe() { return event('observe'); },
    get second() { return event('second', second); },
    get items() { return event('items', iterable); },
  };
  try { return {events, result: [...run(ports)]}; }
  catch (caught) { return {events, caught}; }
}
for (const fn of recoveredArrays) {
  for (const first of [false, true]) for (const second of [false, true]) {
    for (const fault of [null, 'first', 'observe', 'second', 'items', 'iterator', 'next', 'value']) {
      assert.deepEqual(arrayTrace(fn, first, second, fault), arrayTrace(arrayReference, first, second, fault));
    }
  }
}

const replayed = runInNewContext(execFileSync(process.argv[2], ['--replayed-decision-sources'], {encoding: 'utf8'}));
assert.equal(replayed.length, 4);
function replayReference(ports, armEffects) {
  const select = side => {
    if (armEffects) void ports.mark;
    return ports[side];
  };
  const value = (ports.first && (ports.observe, ports.second) ? select('left') : select('right')) ?
    ports.good : ports.bad;
  return ports.outer(ports.inner(value === undefined ? ports.missing() : value.key));
}
function replayTrace(run, first, second, good, bad, fault) {
  const events = [];
  const event = (name, result) => {
    events.push(name);
    if (name === fault) throw error;
    return result;
  };
  const present = {get key() { return event('key', marker); }};
  const absent = {};
  const ports = {
    get first() { return event('first', first); },
    get observe() { return event('observe'); },
    get second() { return event('second', second); },
    get mark() { return event('mark'); },
    get left() { return event('left', true); },
    get right() { return event('right', false); },
    get good() { return event('good', good ? present : undefined); },
    get bad() { return event('bad', bad ? present : undefined); },
    get outer() { return event('outer', function(value) {
      assert.equal(this, ports);
      return event('outer-call', value);
    }); },
    get inner() { return event('inner', function(value) {
      assert.equal(this, ports);
      return event('inner-call', value);
    }); },
    get missing() { return event('missing', function() {
      assert.equal(this, ports);
      return event('missing-call', absent);
    }); },
  };
  try { return {events, result: run(ports)}; }
  catch (caught) { return {events, caught}; }
}
let replayScenarios = 0;
for (const [i, fn] of replayed.entries()) {
  const reference = ports => replayReference(ports, i % 2 === 1);
  for (const first of [false, true]) for (const second of [false, true]) {
    for (const good of [false, true]) for (const bad of [false, true]) {
      for (const fault of [null, 'first', 'observe', 'second', 'mark', 'left', 'right', 'good', 'bad',
        'outer', 'inner', 'missing', 'missing-call', 'key', 'inner-call', 'outer-call']) {
        const actual = replayTrace(fn, first, second, good, bad, fault);
        const expected = replayTrace(reference, first, second, good, bad, fault);
        assert.deepEqual(actual.events, expected.events);
        assert.equal(actual.caught, expected.caught);
        if (!expected.caught) assert.equal(actual.result === marker, expected.result === marker);
        ++replayScenarios;
      }
    }
  }
}
console.log(`replayed decision selection: ${replayScenarios} getter/receiver/exception scenarios`);

const retainedJoint = runInNewContext(execFileSync(process.argv[2], ['--retained-joint-sources'], {encoding: 'utf8'}));
assert.equal(retainedJoint.length, 4);
function jointReference(ports, late) {
  const value = ports.first || (ports.observe, ports.second) ? (ports.mark, undefined) : ports.value();
  const kept = value !== null && (ports.observe, value !== undefined) ? value : (ports.mark, undefined);
  if (!ports.enabled) return;
  return late ? ports.accept(ports.test() ? ports.yes() : ports.no(), kept) :
    ports.accept(kept, ports.test() ? ports.yes() : ports.no());
}
function jointTrace(run, first, second, value, enabled, positive, fault, ordinal) {
  const trace = [];
  let hits = 0;
  const event = (name, result) => {
    trace.push([name]);
    if (name === fault && ++hits === ordinal) throw error;
    return result;
  };
  const ports = {};
  for (const [name, result] of Object.entries({first, observe: null, second, mark: null, enabled})) {
    Object.defineProperty(ports, name, {get() { return event(name, result); }});
  }
  for (const [name, result] of Object.entries({value, test: positive, yes: marker, no: hostile, accept: marker})) {
    Object.defineProperty(ports, name, {get() {
      return event(name, function(...args) {
        trace.push(['receiver', this === ports]);
        for (const arg of args) trace.push(['argument', arg]);
        return event(name + '-call', result);
      });
    }});
  }
  try { return {trace, result: run(ports)}; }
  catch (caught) { return {trace, result: caught}; }
}
let jointScenarios = 0;
for (const [i, fn] of retainedJoint.entries()) {
  const reference = ports => jointReference(ports, i % 2 === 1);
  for (const first of [false, true]) for (const second of [false, true]) {
    for (const value of [undefined, null, false, 0, marker, hostile]) {
      for (const enabled of [false, true]) for (const positive of [false, true]) {
        for (const [fault, ordinal] of [[null, 0], ['observe', 2], ['mark', 2],
          ...['first', 'observe', 'second', 'mark', 'value', 'value-call', 'enabled', 'accept',
            'test', 'test-call', 'yes', 'yes-call', 'no', 'no-call', 'accept-call'].map(name => [name, 1])]) {
          compare(jointTrace(fn, first, second, value, enabled, positive, fault, ordinal),
            jointTrace(reference, first, second, value, enabled, positive, fault, ordinal));
          ++jointScenarios;
        }
      }
    }
  }
}
console.log(`retained joint decision: ${jointScenarios} keep/receiver/exception scenarios`);
