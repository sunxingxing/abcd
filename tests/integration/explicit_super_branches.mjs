// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
import {pathToFileURL} from 'node:url';

const [, , source, emitted] = process.argv;
const code = await readFile(source);
const original = await import(`data:text/javascript;base64,${code.toString('base64')}`);
const candidate = await import(pathToFileURL(emitted));

function observe(Type, inputKind, foreignTarget) {
  const trace = [];
  const marker = {};
  const array = [1, 2, undefined];
  const iterable = {
    *[Symbol.iterator]() {
      trace.push('iterator');
      yield 'first';
      trace.push('next');
      if (inputKind === 'throwing') throw marker;
      yield 'second';
    },
  };
  if (inputKind === 'custom' || inputKind === 'throwing')
    array[Symbol.iterator] = iterable[Symbol.iterator];
  const input = inputKind === 'empty' ? [] : inputKind === 'number' ? 5 :
    inputKind === 'iterable' ? iterable : array;
  class Alternate {}
  const Target = foreignTarget ? Alternate : Type;
  try {
    const value = Reflect.construct(Type, [input], Target);
    return {values: value.values, target: Object.getPrototypeOf(value) === Target.prototype, trace};
  } catch (error) {
    return {thrown: error === marker ? 'marker' : error.name, trace};
  }
}

let cases = 0;
for (const type of ['Mixed', 'Reverse', 'Both']) {
  for (const input of ['array', 'empty', 'number', 'iterable', 'custom', 'throwing']) {
    for (const foreignTarget of [false, true]) {
      const expected = observe(original[type], input, foreignTarget);
      assert.deepEqual(observe(candidate[type], input, foreignTarget), expected, `${type}/${input}`);
      ++cases;
    }
  }
}

function singleton(make) {
  const calls = [];
  class Parent {
    constructor(...values) {
      calls.push({values, target: new.target === Alternate});
    }
  }
  class Alternate {}
  const Type = make(Parent);
  const first = Reflect.construct(Type, [1, undefined], Alternate);
  const second = new Type(2);
  return {calls, same: first === second, target: Object.getPrototypeOf(first) === Alternate.prototype};
}

assert.deepEqual(singleton(candidate.makeSingleton), singleton(original.makeSingleton));
++cases;

function observeReturn(Type, override, throwsOnIteration) {
  const events = [];
  const marker = {};
  const values = [1, 2];
  values[Symbol.iterator] = function* () {
    events.push('iterate');
    yield 1;
    events.push('resume');
    if (throwsOnIteration) throw marker;
    yield 2;
  };
  try {
    const result = new Type(override, values);
    return {same: result === override, values: result.values, events};
  } catch (error) {
    return {thrown: error === marker ? 'marker' : error.name, events};
  }
}

for (const [name, overrides] of [
  ['ReturnOrSpread', [undefined, {}, null, 7]],
  ['CheckedReturn', [true, false]],
]) {
  for (const override of overrides) {
    for (const throwsOnIteration of [true, false]) {
      assert.deepEqual(
        observeReturn(candidate[name], override, throwsOnIteration),
        observeReturn(original[name], override, throwsOnIteration),
        `${name}/${String(override)}/${throwsOnIteration}`,
      );
      ++cases;
    }
  }
}
function observeLexicalReceiver(Type, name, mode, foreignTarget) {
  const events = [];
  const marker = {};
  const cached = {};
  const value = {tag: 'single'};
  const values = [value, 5];
  values[Symbol.iterator] = function* () {
    events.push('iterate');
    yield value;
    if (mode === 'iterator-error') throw marker;
    yield 5;
  };
  const argument = name === 'SpreadReceiver' ? values : value;
  const hook = function (frame) {
    events.push([frame.length, frame[0] === hook, frame[1] === argument]);
    if (mode === 'hook-error') throw marker;
    if (mode === 'cached') return cached;
    if (mode === 'primitive') return null;
  };
  class Alternate {}
  const Target = foreignTarget ? Alternate : Type;
  const first = name === 'CheckedReceiver' ? mode === 'skip' : hook;
  try {
    const result = Reflect.construct(Type, [first, argument], Target);
    return {
      cached: result === cached,
      prototype: Object.getPrototypeOf(result) === Target.prototype,
      captures: result.read?.call({}) === result,
      values: result.values,
      events,
    };
  } catch (error) {
    return {thrown: error === marker ? 'marker' : error.name, events};
  }
}

for (const [name, modes] of [
  ['RangeReceiver', ['fresh', 'cached', 'primitive', 'hook-error']],
  ['SpreadReceiver', ['fresh', 'cached', 'primitive', 'hook-error', 'iterator-error']],
  ['CheckedReceiver', ['fresh', 'skip']],
]) {
  for (const mode of modes) {
    for (const foreignTarget of [false, true]) {
      assert.deepEqual(
        observeLexicalReceiver(candidate[name], name, mode, foreignTarget),
        observeLexicalReceiver(original[name], name, mode, foreignTarget),
        `${name}/${mode}/${foreignTarget}`,
      );
      ++cases;
    }
  }
}
function observeMemberArgument(Type, mode) {
  const events = [];
  const marker = {};
  class Alternate {}
  const sink = {};
  Object.defineProperty(sink, 'use', {
    configurable: true,
    get() {
      events.push('callee');
      if (mode === 'callee-error') throw marker;
      if (mode === 'not-callable') return null;
      return function (...arguments_) {
        events.push(['call', this === sink, ...arguments_]);
      };
    },
  });
  Object.defineProperty(Alternate.prototype, 'value', {
    get() {
      events.push('argument');
      if (mode === 'argument-error') throw marker;
      if (mode === 'rewrite') Object.defineProperty(sink, 'use', {
        value() { events.push('replacement'); },
      });
      return this.read() === this;
    },
  });
  try {
    const result = Reflect.construct(Type, [sink, mode === 'early', [7]], Alternate);
    return {events, initialized: Object.getPrototypeOf(result) === Alternate.prototype};
  } catch (error) {
    return {events, thrown: error === marker ? 'marker' : error.name};
  }
}

for (const name of ['RangeArgument', 'SpreadArgument']) {
  for (const mode of ['success', 'callee-error', 'argument-error', 'not-callable', 'rewrite', 'early']) {
    assert.deepEqual(
      observeMemberArgument(candidate[name], mode),
      observeMemberArgument(original[name], mode),
      `${name}/${mode}`,
    );
    ++cases;
  }
}
console.log(JSON.stringify({cases}));
