// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import vm from 'node:vm';
import {parseJavaScript} from './class_reference.mjs';

const executable = process.argv[2];
const emit = mode => execFileSync(executable, [mode], {
  encoding: 'utf8', timeout: 30_000, maxBuffer: 4 * 1024 * 1024,
});
const cases = emit('--names').trim().split('\n').map(line => JSON.parse(line));
assert.equal(cases.length, 1296);
const kinds = new Map([
  ['function', {constructable: true}], ['arrow', {}],
  ['async-function', {async: true}], ['async-arrow', {async: true}],
  ['generator', {generator: true}], ['async-generator', {async: true, generator: true}],
]);
let mutations=0;
const snapshots = emit('--snapshot-names').trim().split('\n').map(JSON.parse);
assert.equal(snapshots.length, 150);
const methods = emit('--method-names').trim().split('\n').map(JSON.parse);
assert.equal(methods.length, 37);
assert.equal(methods.filter(row => row.callable === 'setter').length, 1);
for (const {source, key, name, callable} of methods) {
  const context = vm.createContext({});
  const factory = vm.runInContext(source, context);
  const object = factory();
  assert.deepEqual(Reflect.ownKeys(object), [key]);
  assert.equal(Object.getPrototypeOf(object), vm.runInContext('Object.prototype', context));
  if (callable === 'setter') {
    const descriptor = Object.getOwnPropertyDescriptor(object, key);
    assert.equal(descriptor.get, undefined);
    assert.equal(descriptor.set.name, 'set ' + key);
    assert.equal(descriptor.set.length, 1);
    const receiver = {};
    assert.equal(Reflect.apply(descriptor.set, receiver, [1]), receiver);
    continue;
  }
  const method = object[key];
  assert.deepEqual(Object.getOwnPropertyDescriptor(object, key), {
    value: method, writable: true, enumerable: true, configurable: true,
  });
  assert.deepEqual(Object.getOwnPropertyDescriptor(method, 'name'), {
    value: name, writable: false, enumerable: false, configurable: true,
  });
  assert.equal(method.length, 1);
  assert.notEqual(method, factory()[key]);
  assert.equal(Object.hasOwn(method, 'prototype'), callable === 'generator-method');
  assert.throws(() => Reflect.construct(method, []), TypeError);
  for (const receiver of [object, {}, Object.create(null)]) {
    const result = Reflect.apply(method, receiver, [17]);
    if (callable === 'generator-method') {
      assert.equal(result.next().value, receiver);
      assert.equal(result.next().done, true);
    } else assert.equal(await result, receiver);
  }
}
for(const test of snapshots.filter(test=>test.place===0&&test.wanted==='saved')) {
  const changed=test.source.replaceAll('"saved"','"wrong"');
  assert.notEqual(changed,test.source);parseJavaScript(changed);
  assert.notEqual(vm.runInNewContext(changed)().name,test.wanted);++mutations;
}
for (const test of [...cases,...snapshots]) {
  const context = vm.createContext({});
  const factory = vm.runInContext(test.source, context);
  const fn = factory();
  assert.equal(typeof fn, 'function');
  assert.equal(fn.name, test.wanted, JSON.stringify(test));
  if(test.sequence&&test.wanted===''&&[1,2,4].includes(test.place)) {
    const pending=[parseJavaScript(test.source)];let sequence;
    while(pending.length){const node=pending.pop();if(node.type==='SequenceExpression'&&
      ['FunctionExpression','ArrowFunctionExpression'].includes(node.expressions.at(-1).type))sequence=node;
      for(const value of Object.values(node)){if(Array.isArray(value)){for(const child of value)if(child?.type)pending.push(child);}else if(value?.type)pending.push(value);}}
    assert.ok(sequence);const value=sequence.expressions.at(-1);
    const changed=test.source.slice(0,sequence.start)+'('+test.source.slice(value.start,value.end)+')'+test.source.slice(sequence.end);
    parseJavaScript(changed);const bad=vm.runInNewContext(changed)();
    assert.notEqual(bad.name,test.wanted,'removing GetValue envelope must change NamedEvaluation');++mutations;
  }
  assert.deepEqual(Object.getOwnPropertyDescriptor(fn, 'name'), {
    value: test.wanted, writable: false, enumerable: false, configurable: true,
  });
  assert.equal(fn.length, 1);
  assert(kinds.has(test.callable));
  const {generator = false, async = false, constructable = false} = kinds.get(test.callable);
  assert.equal(Object.hasOwn(fn, 'prototype'), constructable || generator);
  if (constructable) {
    const value = {};
    assert.equal(Reflect.construct(fn, [value]), value);
  } else assert.throws(() => Reflect.construct(fn, []), TypeError);
  const value = {};
  const result = Reflect.apply(fn, {hostileReceiver: true}, [value]);
  if (generator) {
    const first = async ? await result.next() : result.next();
    assert.equal(first.value, value); assert.equal(first.done, false);
    const sent = {};
    const last = async ? await result.next(sent) : result.next(sent);
    assert.equal(last.value, sent); assert.equal(last.done, true);
    const throwing = fn(value), error = {};
    if (async) {
      await throwing.next(); await assert.rejects(throwing.throw(error), e => e === error);
    } else {
      throwing.next(); assert.throws(() => throwing.throw(error), e => e === error);
    }
  } else {
    assert.equal(async ? await result : result, value);
    if (async) {
      const error = {};
      await assert.rejects(fn({then(_, reject) { reject(error); }}), e => e === error);
    }
  }
  assert.notEqual(factory(), fn);
  Object.defineProperty(fn, 'name', {value: 'changed'});
  assert.equal(fn.name, 'changed');
}

// NamedEvaluation changes the name property without introducing an immutable
// inner binding. The recovered function must still see the outer mutation.
const shadowSource = emit('--name-shadow');
const recovered = vm.runInNewContext(shadowSource)();
const reference = (() => {
  let chosen = function(arg) { return chosen; };
  const saved = chosen; chosen = 42; return saved;
})();
assert.equal(recovered.name, reference.name);
assert.equal(recovered(), reference());
assert.equal(recovered(), 42);
const captured = vm.runInNewContext(emit('--captured-name') + '\nreader;');
assert.equal(captured.name, 'state');
assert.equal(captured(), 42);
const scaled = emit('--name-scale').trim().split('\n').map(line => JSON.parse(line));
assert.deepEqual(scaled.map(test => test.count), [1, 200, 201, 402]);
assert(scaled[2].source.length > scaled[1].source.length && scaled[2].source.length < 2 * scaled[1].source.length);
assert(scaled[3].source.length < 3 * scaled[2].source.length);
for (const test of scaled) {
  const factory = vm.runInNewContext(test.source);
  const functions = factory(), others = factory();
  assert.equal(functions.length, test.count);
  for (const [index, fn] of functions.entries()) {
    assert.equal(fn.name, ''); assert.equal(fn.length, 1);
    assert.equal(fn(index), index); assert.notEqual(fn, others[index]);
  }
  console.log(`native-name family count=${test.count} source length=${test.source.length}`);
}
console.log(`${cases.length} native-name contexts, ${snapshots.length} forwarded snapshots, ${methods.length} method names, ${mutations} valid mutations and mutable capture verified`);

const declarations = emit('--declarations').trim().split('\n').map(JSON.parse);
assert.equal(declarations.length, 10);
for (const {mode, source} of declarations) {
  parseJavaScript(source);
  const promoted = ['direct','moved','unrelated'].includes(mode);
  assert.equal(/^function readState\(/m.test(source), promoted, mode + '\n' + source);
  if (promoted) {
    if (mode === 'unrelated') assert.match(source, /function readState\(reader\)/);
    else assert.doesNotMatch(source, /\breader\b/);
    assert.match(source, /return readState;/);
  }
  if (mode === 'earlyRead') {
    assert.throws(() => vm.runInNewContext(source), {name:'ReferenceError'});
    continue;
  }
  const [get, original] = vm.runInNewContext(source + '\n[receiver, ' + (promoted ? 'readState' : 'reader') + '];');
  assert.equal(original.name, 'readState');
  assert.equal(original(), 42);
  if (mode === 'write') assert.equal(get(), 7);
  else assert.equal(get('shadow'), original);
}
