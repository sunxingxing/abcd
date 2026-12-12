// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
const source = execFileSync(process.argv[2], ['--emit'], {encoding: 'utf8'});
const {default: recovered} = await import(`data:text/javascript;base64,${Buffer.from(source).toString('base64')}`);
assert.equal(recovered.length, 9);
function oracle(initialize, target, first, make) {
  let saved = initialize();
  try { target.field(first(), saved = make()); return saved; }
  catch { return saved; }
}
const mutants = [
  function(initialize, target, first, make) {
    let saved = initialize();
    try { const value = make(); target.field(first(), value); saved = value; return saved; }
    catch { return saved; }
  },
  function(initialize, target, first, make) {
    let saved = initialize();
    try { target.field(first(), (saved = undefined, saved = make())); return saved; }
    catch { return saved; }
  },
  function(initialize, target, first, make) {
    let saved = initialize();
    try { const fn = target.field; fn(first(), saved = make()); return saved; }
    catch { return saved; }
  },
];
const values = [undefined, null, 0, -0, {value: 1}, Symbol('saved')];
const failure = {thrown: true};
function run(fn, old, next, at, replace) {
  const trace = [];
  const step = name => { trace.push(name); if (name === at) throw failure; };
  const target = {};
  Object.defineProperty(target, 'field', {configurable: true, get() {
    step('getter');
    return function(a, b) { trace.push(['receiver', this === target]); assert.equal(a, 17); assert.ok(Object.is(b, next)); step('call'); };
  }});
  const initialize = () => { step('initialize'); return old; };
  const first = () => {
    step('first');
    if (replace) Object.defineProperty(target, 'field', {value() { trace.push('replacement'); }});
    return 17;
  };
  const make = () => { step('make'); return next; };
  try { return {trace, result: fn(initialize, target, first, make), threw: false}; }
  catch (result) { return {trace, result, threw: true}; }
}
let cases = 0;
const negativeDetections = mutants.map(() => 0);
for (const old of values) for (const next of values)
for (const at of ['none', 'initialize', 'getter', 'first', 'make', 'call'])
for (const replace of [false, true]) {
  const expected = run(oracle, old, next, at, replace);
  for (const fn of recovered) { assert.deepEqual(run(fn, old, next, at, replace), expected); ++cases; }
  for (let i = 0; i < mutants.length; ++i) {
    try { assert.deepEqual(run(mutants[i], old, next, at, replace), expected); }
    catch { ++negativeDetections[i]; }
  }
}
assert.ok(negativeDetections.every(count => count > 0));

const postfixSource = execFileSync(process.argv[2], ['--emit-postfix'], {encoding: 'utf8'});
const {default: postfix} = await import(`data:text/javascript;base64,${Buffer.from(postfixSource).toString('base64')}`);
assert.equal(postfix.length, 6);
function postfixOracle(decrement, initialize, target, second, input) {
  let saved = initialize();
  try {
    const member = target.field;
    const first = decrement ? input-- : input++;
    saved = input;
    Reflect.apply(member, target, [first, second]);
  } catch {
    return saved;
  }
  return saved;
}
function observePostfix(fn, input, fault, replace) {
  const trace = [];
  const initial = {initial: true};
  const step = name => { trace.push(name); if (name === fault) throw failure; };
  const second = {};
  const target = {get field() {
    step('get');
    if (fault === 'noncallable') return null;
    return function (first, tail) {
      trace.push(['arguments', this === target, first, tail === second]);
      step('call');
    };
  }};
  const operand = {[Symbol.toPrimitive](hint) {
    trace.push(['hint', hint]);
    step('convert');
    if (replace) Object.defineProperty(target, 'field', {value() { trace.push('replacement'); }});
    return input;
  }};
  try {
    const value = fn(() => { step('initialize'); return initial; }, target, second, operand);
    return {trace, value: value === initial ? 'initial' : value};
  } catch (error) {
    assert.equal(error, failure);
    return {trace, threw: true};
  }
}
let postfixCases = 0;
for (const [i, fn] of postfix.entries()) {
  const oracle = postfixOracle.bind(null, i % 2 === 1);
  for (const input of [-0, 3, 5n, 2 ** 53, NaN, '8', Symbol('invalid')]) {
    for (const fault of ['none', 'initialize', 'get', 'convert', 'call', 'noncallable']) {
      for (const replace of [false, true]) {
        assert.deepEqual(observePostfix(fn, input, fault, replace), observePostfix(oracle, input, fault, replace));
        ++postfixCases;
      }
    }
  }
}
console.log(JSON.stringify({cases, negativeDetections, postfixCases}));
