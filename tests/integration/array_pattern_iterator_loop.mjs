// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const [baselinePath, recoveredPath, mode] = process.argv.slice(2);
const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const baseline = await load(baselinePath);
const recovered = await load(recoveredPath);

const errors = new Map(
  ['lookup', 'call', 'step', 'done', 'value', 'consume', 'outer-close',
    'project lookup', 'project key', 'project call'].map((label) => [label, {label}])
);

async function outcome(invoke, options) {
  const observed = [];
  const fail = (what) => { throw errors.get(what); };
  const rows = {
    [Symbol.iterator]() {
      assert.equal(this, rows);
      observed.push('outer acquire');
      let row = 0;
      return {
        get next() {
          observed.push('outer cache next');
          const iterator = this;
          return function() {
            assert.equal(this, iterator);
            observed.push(`outer next ${row}`);
            if (row > 1) return {done:true};
            const rowNumber = row++;
            const source = {
              [Symbol.iterator]() {
                assert.equal(this, source);
                observed.push(`inner acquire ${rowNumber}`);
                let step = 0;
                const iterator = {
                  get next() {
                    observed.push('inner cache next');
                    return function() {
                      assert.equal(this, iterator);
                      const current = step++;
                      observed.push(`inner next ${current}`);
                      if (options.failure === 'step' && current === options.index) fail('step');
                      if (options.failure === 'step primitive' && current === options.index) return 17;
                      return {
                        get done() {
                          observed.push(`done ${current}`);
                          if (options.failure === 'done' && current === options.index) fail('done');
                          return current === options.limit ? 'exhausted' : 0;
                        },
                        get value() {
                          observed.push(`value ${current}`);
                          if (options.failure === 'value' && current === options.index) fail('value');
                          return rowNumber * 10 + current;
                        },
                      };
                    };
                  },
                };
                if (options.close !== 'absent') Object.defineProperty(iterator, 'return', {
                  get() {
                    observed.push('inner get return');
                    if (options.close === 'lookup') fail('lookup');
                    if (options.close === 'undefined') return undefined;
                    if (options.close === 'null') return null;
                    if (options.close === 'noncallable') return 22;
                    return function(...args) {
                      assert.equal(this, iterator);
                      assert.equal(args.length, 0);
                      observed.push('inner call return');
                      if (options.close === 'call') fail('call');
                      if (options.close === 'primitive') return 'invalid';
                      return {};
                    };
                  },
                });
                return iterator;
              },
            };
            if (mode === '--projected') Object.defineProperties(source, {
              key: {get() {
                assert.equal(this, source);
                observed.push('project key');
                if (options.failure === 'project key') fail('project key');
                return ',';
              }},
              split: {get() {
                assert.equal(this, source);
                observed.push('project lookup');
                if (options.failure === 'project lookup') fail('project lookup');
                return function (separator) {
                  assert.equal(this, source);
                  assert.equal(separator, ',');
                  observed.push('project call');
                  if (options.failure === 'project call') fail('project call');
                  return source;
                };
              }},
            });
            return {done:false, value:source};
          };
        },
        get return() {
          observed.push('outer get return');
          const iterator = this;
          return function() {
            assert.equal(this, iterator);
            observed.push('outer call return');
            if (options.outerFailure) fail('outer-close');
            return {};
          };
        },
      };
    },
  };
  let result;
  try {
    result = ['return', await invoke(rows, (...args) => {
      observed.push(['consume', ...args]);
      if (options.failure === 'consume') fail('consume');
      if (options.failure === 'await rejection' && args.length === 2)
        return Promise.reject(errors.get('consume'));
      return args[0] === 10;
    })];
  } catch (error) {
    result = ['throw', [...errors].find(([,instance]) => instance === error)?.[0] ??
      (error instanceof TypeError ? 'TypeError' : String(error))];
  }
  return {observed,result};
}

const closes = ['absent', 'undefined', 'null', 'noncallable', 'lookup', 'call', 'primitive','success'];
const failures = [undefined, 'step', 'step primitive', 'done', 'value', 'consume'];
if (mode === '--async') failures.push('await rejection');
if (mode === '--projected') failures.push('project lookup', 'project key', 'project call');
let cases = 0;
for (const close of closes) {
  for (const failure of failures) {
    for (const limit of [0,1,3]) {
      for (const index of [0,1]) {
        for (const outerFailure of [false,true]) {
          const options = {close,failure,limit,index,outerFailure};
          for (const name of ['read', 'choose']) {
            const actual = await outcome(recovered[name], options);
            const expected = await outcome(baseline[name], options);
            assert.deepEqual(actual, expected, JSON.stringify({name, ...options}));
            cases++;
          }
        }
      }
    }
  }
}
console.log(JSON.stringify({cases}));
