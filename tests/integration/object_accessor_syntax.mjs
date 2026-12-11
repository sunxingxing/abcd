// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { pathToFileURL } from 'node:url';
const { default: factories } = await import(pathToFileURL(process.argv[2]));
const keys = ['value', '__proto__', 'constructor', 'prototype', 'name', 'length', '', 'a b', '0', '值'];
assert.equal(factories.length, keys.length * 2);
for (const [index, factory] of factories.entries()) {
  const key = keys[Math.floor(index / 2)];
  const hasDefault = index % 2 === 1;
  const object = factory();
  assert.deepEqual(Reflect.ownKeys(object), [key]);
  assert.equal(Object.getPrototypeOf(object), Object.prototype);
  const descriptor = Object.getOwnPropertyDescriptor(object, key);
  assert.equal(descriptor.enumerable, true);
  assert.equal(descriptor.configurable, true);
  assert.equal('value' in descriptor, false);
  assert.equal(descriptor.get.name, `get ${key}`);
  assert.equal(descriptor.set.name, `set ${key}`);
  assert.equal(descriptor.get.length, 0);
  assert.equal(descriptor.set.length, hasDefault ? 0 : 1);
  assert.equal(descriptor.set.call(object, undefined), hasDefault ? false : undefined);
  assert.equal(object[key], true);
  assert.equal(descriptor.set.call(object, 17), 17);
  for (const method of [descriptor.get, descriptor.set]) {
    assert.equal(Object.hasOwn(method, 'prototype'), false);
    assert.throws(() => Reflect.construct(method, []), TypeError);
  }
  const second = Object.getOwnPropertyDescriptor(factory(), key);
  assert.notEqual(descriptor.get, second.get);
  assert.notEqual(descriptor.set, second.set);
}
console.log(JSON.stringify({ syntax_cases: factories.length, abc_equivalence: false }));
