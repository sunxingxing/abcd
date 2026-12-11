// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';

const invoke = Reflect.apply;
const units = execFileSync(process.argv[2], ['--hosted-call'], {encoding: 'utf8'})
  .trim().split('\n').map(line => JSON.parse(line));
assert.equal(units.length, 5);

const receiver = {name: 'receiver'};
const completion = {};
const hostile = () => { assert.fail('unexpected lookup or re-read'); };
let cases = 0;
for (const {source, saved, savedReceiver, catch: catches} of units) {
  const run = Function('arkCallReceiver', `return class Fixture { ${source} };`)(invoke).prototype.run;
  if (savedReceiver) {
    for (const fault of [null, 'factory', 'getter', 'firstCall', 'intervening', 'secondCall', 'noncallable']) {
      for (const token of [completion, undefined, false]) {
        const events = [];
        const holder = {};
        let calls = 0;
        const method = function (...args) {
          events.push(['invoke', this, args]);
          if (fault === (++calls === 1 ? 'firstCall' : 'secondCall')) throw token;
          return token;
        };
        Object.defineProperties(method, {call: {get: hostile}, apply: {get: hostile}});
        Object.defineProperty(holder, 'run', {configurable: true, get() {
          events.push(['getter', this]);
          if (fault === 'getter') throw token;
          return fault === 'noncallable' ? 42 : method;
        }});
        let factories = 0;
        const factory = function () {
          events.push(['factory', this]);
          if (++factories === 1) {
            if (fault === 'factory') throw token;
            return holder;
          }
          Object.defineProperty(holder, 'run', {get: hostile});
          if (fault === 'intervening') throw token;
          return {};
        };
        let actual;
        let threw = false;
        try {
          Reflect.apply = hostile;
          actual = invoke(run, receiver, [factory]);
        } catch (error) {
          threw = true;
          actual = error;
        } finally {
          Reflect.apply = invoke;
        }
        assert.equal(threw, !catches && fault !== null);
        if (fault === 'noncallable') assert(actual instanceof TypeError);
        else assert.equal(actual, token);
        const expected = [['factory', undefined]];
        if (fault !== 'factory') expected.push(['getter', holder]);
        if ([null, 'firstCall', 'intervening', 'secondCall'].includes(fault))
          expected.push(['invoke', holder, []]);
        if ([null, 'intervening', 'secondCall'].includes(fault)) expected.push(['factory', undefined]);
        if (fault === null || fault === 'secondCall') expected.push(['invoke', holder, [true]]);
        assert.deepEqual(events, expected);
        cases++;
      }
    }
    continue;
  }
  for (const fault of [null, 'callee', 'noncallable', ...(saved ? ['getter', 'intervening'] : [])]) {
    const tokens = [completion, undefined, false];
    for (const token of tokens) {
      const events = [];
      const method = new Proxy(function () {}, {
        apply(_target, rawReceiver, args) {
          events.push(['invoke', rawReceiver, args]);
          if (fault === 'callee') throw token;
          return token;
        },
      });
      Object.defineProperties(method, {
        call: {get: hostile},
        apply: {get: hostile},
      });
      const holder = function () {
        events.push(['intervening', this]);
        Object.defineProperty(holder, 'run', {get: hostile});
        if (fault === 'intervening') throw token;
      };
      Object.defineProperty(holder, 'run', {configurable: true, get() {
        events.push(['getter', this]);
        if (fault === 'getter') throw token;
        return fault === 'noncallable' ? 42 : method;
      }});

      let actual;
      try {
        Reflect.apply = hostile;
        actual = invoke(run, receiver, [saved ? holder : fault === 'noncallable' ? 42 : method]);
      } finally {
        Reflect.apply = invoke;
      }
      if (fault === 'noncallable') assert(actual instanceof TypeError);
      else assert.equal(actual, token);
      const expected = [];
      if (saved) {
        expected.push(['getter', holder]);
        if (fault !== 'getter') expected.push(['intervening', undefined]);
      }
      if (fault === null || fault === 'callee') expected.push(['invoke', receiver, saved ? [holder, receiver] : []]);
      assert.deepEqual(events, expected);
      cases++;
    }
  }
}
console.log(`${cases} hosted receiver call cases`);
