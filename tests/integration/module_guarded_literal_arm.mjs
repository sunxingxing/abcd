// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {dirname, join} from 'node:path';
const url = text => 'data:text/javascript;base64,' + Buffer.from(text).toString('base64');
const dependencyUrl = url(readFileSync(join(dirname(process.argv[2]), 'dependency.js'), 'utf8'));
const dependency = await import(dependencyUrl);
// Both modules import the same live binding. Only the external test loader
// resolves this fixture dependency; the engine sees the compiled ABC alone.
const load = async path => import(url(readFileSync(path, 'utf8').replace(/(['"])\.\/dependency\.js\1/g, JSON.stringify(dependencyUrl))));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;
function model(target, source) {
  const method = target.method;
  let value;
  if (source.a) {
    const test = source.test;
    if (Reflect.apply(test, source, [])) {
      const yes = source.yes;
      value = Reflect.apply(yes, source, []);
    }
  } else {
    const receiver = dependency.factory;
    const no = receiver.no;
    const argument = {x: source.x};
    value = Reflect.apply(no, receiver, [argument]);
  }
  return Reflect.apply(method, target, [{value}]);
}
function observe(fn) {
  const rows = [];
  for (let a = 0; a < 8; ++a) for (let b = 0; b < 8; ++b)
  for (let fail = 0; fail < 12; ++fail)
  for (const mutate of [false, true]) for (const missing of [false, true]) {
    const token = {}, fault = {}, trace = [];
    const values = [undefined, null, false, 0, NaN, '', 7, token];
    const encode = value => value === token ? 'token' : value === fault ? 'fault' :
      value === undefined ? 'undefined' : Number.isNaN(value) ? 'NaN' : value;
    let count = 0;
    const touch = (...args) => { trace.push(args.map(encode)); if (++count === fail) throw fault; };
    const target = {get method() { touch('method'); return function(argument) {
      touch('call', this === target, Object.keys(argument).join(','), argument.value); return argument.value;
    }; }};
    const factory = {get no() { touch('no.get'); return function(argument) {
      touch('no.call', this === factory, Object.keys(argument).join(','), argument.x); return token;
    }; }};
    const replacement = {no() { touch('replacement.factory'); return 99; }};
    dependency.setFactory(missing ? undefined : factory);
    const source = {get a() {
      touch('a');
      if (mutate) Object.defineProperty(target, 'method', {value() { touch('replacement.method'); return 99; }});
      return values[a];
    }, get test() { touch('test.get'); return function() { touch('test.call', this === source); return values[b]; }; },
    get yes() { touch('yes.get'); return function() { touch('yes.call', this === source); return token; }; },
    get x() { touch('x'); if (mutate) dependency.setFactory(replacement); return token; }};
    let result;
    try { result = ['return', encode(fn(target, source))]; }
    catch (error) { result = ['throw', error === fault ? 'fault' : error.name]; }
    rows.push([trace, result]);
  }
  return rows;
}
const expected = observe(model);
assert.deepEqual(observe(original.attempt), expected);
if (candidate) assert.deepEqual(observe(candidate.attempt), expected);
assert.notDeepEqual(observe((target, source) => {
  const argument = {value: source.a ? (source.test() ? source.yes() : undefined) : dependency.factory.no({x: source.x})};
  return target.method(argument);
}), expected);
assert.notDeepEqual(observe((target, source) => target.method({value: source.a ?
  (source.test() ? source.yes() : undefined) : (() => {
    const argument = {x: source.x};
    return dependency.factory.no(argument);
  })()})), expected);
console.log(JSON.stringify({cases: expected.length, mutants: 2, decompiled: !!candidate}));
