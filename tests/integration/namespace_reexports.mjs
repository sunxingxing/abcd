// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
let fresh = 0;
const load = path => import('data:text/javascript;base64,' + Buffer.from(
  readFileSync(path, 'utf8') + `\n// instance ${++fresh}`).toString('base64'));
function observe(module) {
  const {first, second} = module;
  first.set(0);
  const result = [Object.keys(module).sort(), first === second,
    Object.getPrototypeOf(first) === null, Object.isExtensible(first),
    Reflect.ownKeys(first).map(key => typeof key === 'symbol' ? key.description : key),
    module.read(), first.value, second.value];
  for (const value of [3, -0, NaN, 'changed']) {
    first.set(value);
    result.push([first.value, second.value, module.read()]);
  }
  const descriptor = Object.getOwnPropertyDescriptor(first, 'value');
  result.push([descriptor.enumerable, descriptor.configurable, descriptor.writable]);
  result.push(Reflect.set(first, 'value', 'forged'));
  result.push([first.value, second.value, module.read()]);
  first.set(0);
  return result;
}
const source = await load(process.argv[2]);
const expected = observe(source);
assert.equal(expected[1], true);
assert.equal(expected[2], true);
assert.equal(expected[3], false);
assert.deepEqual(expected[5], [0, 17]);
assert.equal(expected.at(-2), false);
if (process.argv[3]) assert.deepEqual(observe(await load(process.argv[3])), expected);
const mutants = [
  {...source, second: {...source.second}},
  {...source, read: () => [0, 17]},
  {...source, read: () => [source.first.value, 99]},
];
for (const mutant of mutants) assert.notDeepEqual(observe(mutant), expected);
console.log(JSON.stringify({cases: expected.length, mutants: mutants.length, decompiled: !!process.argv[3]}));
