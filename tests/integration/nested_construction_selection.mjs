// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { dirname, join } from 'node:path';

const url = text => 'data:text/javascript;base64,' + Buffer.from(text).toString('base64');
const dependencyUrl = url(readFileSync(join(dirname(process.argv[2]), 'dependency.js'), 'utf8'));
const dependency = await import(dependencyUrl);
const load = path => import(url(readFileSync(path, 'utf8')
  .replace(/(['"])\.\/dependency\.js\1/g, JSON.stringify(dependencyUrl))));
const original = await load(process.argv[2]);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;

function verify(module) {
  let cases = 0;
  for (const call of [false, true]) {
    const evaluate = call ? module.callWithValue : module.returnValue;
    for (const testValue of [false, '', true, {}]) {
      for (const [expected, matches] of [[1, true], [2, false]]) {
        for (const extra of [false, true]) {
          const events = call ? ['callee'] : [];
          events.push('test.get', 'test.call');
          if (testValue) {
            events.push('mode', 'expected', 'compare');
            if (!matches) events.push('extra');
          }
          if (call) events.push('call');
          for (let fail = -1; fail < events.length; ++fail) {
            const trace = [];
            const fault = {};
            const touch = name => {
              trace.push(name);
              if (trace.length === fail + 1) throw fault;
            };
            const input = {
              get test() {
                touch('test.get');
                return function() {
                  assert.equal(this, input);
                  touch('test.call');
                  Object.defineProperty(owner, 'call', { value() { assert.fail('callee was reread'); } });
                  return testValue;
                };
              },
              get mode() {
                touch('mode');
                return { [Symbol.toPrimitive]() { touch('compare'); return 1; } };
              },
              get expected() { touch('expected'); return expected; },
              get extra() { touch('extra'); return extra; },
            };
            const owner = { get call() {
              touch('callee');
              return function(value) {
                assert.equal(this, owner);
                touch('call');
                return value;
              };
            }};
            if (fail >= 0) {
              assert.throws(() => evaluate(input, owner), error => error === fault);
              assert.deepEqual(trace, events.slice(0, fail + 1));
            } else {
              const expectedValue = !testValue ? {} : matches
                ? { matched: true } : { matched: false, width: extra ? 30 : 40 };
              const value = evaluate(input, owner);
              assert.deepEqual(value, expectedValue);
              assert.deepEqual(Object.keys(value), Object.keys(expectedValue));
              assert.deepEqual(trace, events);
            }
            ++cases;
          }
        }
      }
    }
  }
  return cases;
}

function verifyModule(run) {
  let cases = 0;
  for (const matches of [false, true]) for (const extra of [false, true]) {
    const events = ['callee', 'mode', 'expected'];
    if (!matches) events.push('extra', 'preferred');
    events.push('call');
    for (let fail = -1; fail < events.length; ++fail) {
      const trace = [];
      const fault = {};
      const touch = name => {
        trace.push(name);
        if (trace.length === fail + 1) throw fault;
      };
      dependency.useConfig({
        get expected() { touch('expected'); return matches ? 1 : 0; },
        get preferred() { assert.fail('expected the replacement module binding'); },
      });
      const input = {
        get mode() { touch('mode'); return 1; },
        get extra() {
          touch('extra');
          dependency.useConfig({ get preferred() { touch('preferred'); return true; } });
          return extra;
        },
      };
      const owner = { get call() {
        touch('callee');
        return function(value) {
          assert.equal(this, owner);
          touch('call');
          return value;
        };
      }};
      if (fail >= 0) {
        assert.throws(() => run(input, owner), error => error === fault);
        assert.deepEqual(trace, events.slice(0, fail + 1));
      } else {
        assert.deepEqual(run(input, owner), matches
          ? { matched: true } : { matched: false, width: extra ? 30 : 40 });
        assert.deepEqual(trace, events);
      }
      ++cases;
    }
  }
  return cases;
}

const cases = verify(original) + verifyModule(original.callWithModule);
if (candidate) assert.equal(verify(candidate) + verifyModule(candidate.callWithModule), cases);
console.log(JSON.stringify({ cases, decompiled: !!candidate }));
