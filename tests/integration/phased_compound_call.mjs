// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const dataUrl = source => 'data:text/javascript;base64,' + Buffer.from(source).toString('base64');
const builderUrl = dataUrl('export let Builder; export const select = value => { Builder = value; };');
const {select} = await import(builderUrl);
const load = file => import(dataUrl(readFileSync(file, 'utf8').replace(
  /(['"])compound_builder\1/g, JSON.stringify(builderUrl))));
const fault = {};
const identity = {};
let cases = 0;

for (const file of process.argv.slice(2)) {
  const api = await load(file);
  for (const construct of [true, false]) {
    const run = (inner, value, stop) => {
      const trace = [];
      const hit = (name, result) => {
        trace.push(name);
        if (name === stop) throw fault;
        return result;
      };
      const receiver = {
        get observe() {
          return hit('method', function (...args) {
            assert.equal(this, receiver);
            return hit('call', args);
          });
        },
      };
      const replaceMethod = () => {
        Object.defineProperty(receiver, 'observe', {
          value() { assert.fail('the method was read again after argument evaluation'); },
        });
      };
      const input = {
        get first() { replaceMethod(); return hit('first', value); },
        get inner() {
          return hit('inner', inner ? {get value() { return hit('value', value); }} : inner);
        },
        get last() { return hit('last', identity); },
        start() { assert.equal(this, input); return hit('start', identity); },
        end() { assert.equal(this, input); return hit('end', identity); },
      };
      function Build(items) {
        assert.equal(new.target, Build);
        this.items = hit('constructor', items);
      }
      const result = construct
        ? api.construct(receiver, Build, input, () => hit('suffix', identity))
        : api.withObject(receiver, input, () => hit('before', identity));
      const order = construct
        ? ['method', 'first', 'inner', ...(inner ? ['value'] : []), 'last', 'constructor', 'suffix', 'call']
        : ['method', 'before', 'first', 'last', 'call'];
      const index = order.indexOf(stop);
      assert.deepEqual(trace, index < 0 ? order : order.slice(0, index + 1));
      if (index >= 0) {
        assert.equal(result, fault);
      } else if (construct) {
        assert.equal(Object.getPrototypeOf(result[0]), Build.prototype);
        assert.equal(result[1], identity);
        assert.deepEqual(result[0].items, [
          {value}, {value: (inner ? value : undefined) ?? ''}, {value: identity},
        ]);
      } else {
        assert.equal(result[0], identity);
        const {items} = result[1];
        assert.deepEqual(items.map(item => item.value), [value ?? '', identity]);
        assert.equal(items[0].callback(), identity);
        assert.equal(items[1].callback(), identity);
        assert.deepEqual(trace.slice(-2), ['start', 'end']);
      }
      ++cases;
    };
    for (const inner of [null, undefined, true]) {
      for (const value of [undefined, null, false, -0, NaN, '', identity]) run(inner, value);
    }
    for (const stop of ['method', 'before', 'first', 'inner', 'value', 'last', 'constructor', 'suffix', 'call']) {
      run(true, -0, stop);
    }
  }
  for (const value of [null, undefined, -0, false, NaN, identity]) {
    for (const stop of [undefined, 'method', 'get', 'construct', 'call']) {
      const trace = [];
      const hit = name => {
        trace.push(name);
        if (name === stop) throw fault;
      };
      function WrongBuilder() { assert.fail('the live binding was read out of order'); }
      function Build(label, items) {
        assert.equal(new.target, Build);
        hit('construct');
        this.label = label;
        this.items = items;
      }
      const receiver = {
        get observe() {
          hit('method');
          select(Build);
          return function (argument) {
            assert.equal(this, receiver);
            hit('call');
            return argument;
          };
        },
      };
      const input = {
        get(key) {
          assert.equal(this, input);
          assert.equal(key, 'key');
          hit('get');
          select(WrongBuilder);
          return value;
        },
      };
      select(WrongBuilder);
      const result = api.fromModule(receiver, input);
      const order = ['method', 'get', 'construct', 'call'];
      if (stop) {
        assert.equal(result, fault);
        assert.deepEqual(trace, order.slice(0, order.indexOf(stop) + 1));
      } else {
        assert.equal(Object.getPrototypeOf(result), Build.prototype);
        assert.equal(result.label, 'constant');
        assert.deepEqual(result.items, [value ?? '']);
        assert.deepEqual(trace, order);
      }
      ++cases;
    }
  }
}
console.log(JSON.stringify({cases, decompiled: process.argv.length > 3}));
