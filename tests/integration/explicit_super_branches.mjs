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
console.log(JSON.stringify({cases}));
