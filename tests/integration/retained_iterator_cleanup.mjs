// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
import {pathToFileURL} from 'node:url';

const [source, recovered] = process.argv.slice(2);
const {run: original} = await import('data:text/javascript;base64,' +
    Buffer.from(await readFile(source)).toString('base64'));
const {run: emitted} = await import(pathToFileURL(recovered));

function observe(run, stop, close, failCleanup = false) {
  const events = [], failure = {}, payload = {};
  let next = 0;
  const iterator = {
    next() {
      assert.equal(this, iterator);
      events.push('next');
      return next < 3 ? {value: next++, done: false} : {done: true};
    },
    get return() {
      assert.equal(this, iterator);
      events.push('return getter');
      if (!close) return undefined;
      return function () {
        assert.equal(this, iterator);
        events.push('return call');
        return {};
      };
    },
  };
  const actions = {
    test(item) { assert.equal(this, actions); return item === stop; },
    value() { events.push('payload'); return payload; },
    exhausted() { events.push('exhausted'); },
    get cleanup() {
      events.push('cleanup getter');
      return function () {
        assert.equal(this, actions);
        events.push('cleanup call');
        if (failCleanup) throw failure;
      };
    },
    done() { return 'done'; },
  };
  const iterable = {[Symbol.iterator]: () => iterator};
  try {
    const value = run(iterable, actions);
    return {events, value: value === payload ? 'payload' : value};
  } catch (error) {
    assert.equal(error, failure);
    return {events, value: 'cleanup failure'};
  }
}

let cases = 0;
for (const stop of [0, 2, 3]) for (const close of [false, true]) {
  assert.deepEqual(observe(emitted, stop, close), observe(original, stop, close));
  const thrown = observe(emitted, stop, close, true);
  const reads = thrown.events.filter(event => event === 'return getter');
  assert.equal(reads.length, stop === 3 ? 0 : 1);
  if (reads.length) {
    assert(thrown.events.indexOf('payload') < thrown.events.indexOf('return getter'));
    assert(thrown.events.indexOf('return getter') < thrown.events.indexOf('cleanup getter'));
  }
  assert.equal(thrown.value, 'cleanup failure');
  cases += 2;
}
console.log(JSON.stringify({cases}));
