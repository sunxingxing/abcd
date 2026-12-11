// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const [original, recovered] = await Promise.all(process.argv.slice(2).map(load));
const failure = new Error('iterator hook failed');
let cases = 0;

function iterable(log, count, fault) {
  return {
    [Symbol.iterator]() {
      log.push('acquire');
      let index = 0;
      const event = name => {
        log.push(name);
        if (name === fault) throw failure;
      };
      return {
        get next() {
          event('get next');
          const iterator = this;
          return function() {
            assert.equal(this, iterator);
            const at = index++;
            event(`next ${at}`);
            return {
              get done() { event(`done ${at}`); return at >= count; },
              get value() { event(`value ${at}`); return at + 3; },
            };
          };
        },
        get return() {
          event('get return');
          const iterator = this;
          return function() { assert.equal(this, iterator); event('return'); return {}; };
        },
      };
    },
  };
}

async function check(run) {
  async function outcome(module) {
    const log = [];
    try {
      return ['return', await run(module, log), log];
    } catch (error) {
      return ['throw', error, log];
    }
  }
  const expected = await outcome(original);
  const actual = await outcome(recovered);
  if (expected[1] === failure) assert.equal(actual[1], failure);
  assert.deepEqual(actual, expected);
  cases++;
}

for (const count of [0, 1, 2, 3]) {
  for (const fault of [undefined, 'get next', 'next 0', 'next 1', 'done 0', 'value 1', 'get return', 'return']) {
    await check((module, log) => module.captured(iterable(log, count, fault))());
    await check(async (module, log) => (await module.stepped(Promise.resolve(), () => {
      log.push('source');
      return iterable(log, count, fault);
    }))());
    await check((module, log) => {
      const rows = [0, 1].map(row => ({
        split(separator) {
          log.push(`split ${row} ${separator}`);
          return iterable(log, count, fault);
        },
      }));
      return module.capturedLoop(rows).map(fn => fn());
    });
  }
}
await check(module => module.capturedLoop([]));
await check(async module => (await module.stepped(Promise.reject(failure), () => assert.fail('source called')))());
console.log(JSON.stringify({cases}));
