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
console.log(JSON.stringify({cases}));
