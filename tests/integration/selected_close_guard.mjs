// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
import {pathToFileURL} from 'node:url';

const [source, recovered] = process.argv.slice(2);
const {run: original} = await import('data:text/javascript;base64,' +
    Buffer.from(await readFile(source)).toString('base64'));
const {run: emitted} = await import(pathToFileURL(recovered));

function observe(run, second, value, fail, close) {
  const events = [];
  const failure = {};
  const captured = {};
  const initial = {};
  const saved = {};
  const record = event => {
    events.push(event);
    if (event === fail) throw failure;
  };
  const identify = result => {
    if (result === captured) return 'captured';
    if (result === initial) return 'initial';
    if (result === saved) return 'saved';
    if (result === 7) return 'alternate';
    throw new Error('unexpected completion value');
  };
  const iterable = (owner, items) => ({
    [Symbol.iterator]() {
      record(owner + ':get iterator');
      let i = 0;
      const iterator = {
        next() {
          assert.equal(this, iterator);
          record(owner + ':next');
          return i === items.length ? {done: true} : {value: items[i++], done: false};
        },
        get return() {
          assert.equal(this, iterator);
          record(owner + ':read return');
          if (close === 'absent') return undefined;
          return function () {
            assert.equal(this, iterator);
            record(owner + ':call return');
            return close === 'primitive' ? 0 : {};
          };
        },
      };
      return iterator;
    },
  });
  let initialReads = 0;
  const actions = {
    get initial() { record('initial'); return initialReads++ ? initial : captured; },
    test(item) { assert.equal(this, actions); record('test'); return item === 0; },
    value() { assert.equal(this, actions); record('write saved'); return saved; },
    next(item) {
      assert.equal(this, actions);
      record('inner object');
      return iterable('inner', item === 0 && second ? [] : [value]);
    },
    catch(error, snapshot) {
      assert.equal(this, actions);
      record('catch');
      events.push(error === failure ? 'original failure' : error.name);
      assert(snapshot === initial || snapshot === saved);
      return snapshot;
    },
    done(capture) { assert.equal(this, actions); record('done'); return capture; },
  };
  const outer = iterable('outer', value === null ? [] : [0, 1]);
  try {
    return {events, completion: identify(run(outer, actions))};
  } catch (error) {
    assert.equal(error, failure);
    return {events, completion: 'caller observed original failure'};
  }
}

let cases = 0;
for (const second of [false, true]) for (const value of [null, 0, 1]) {
  for (const fail of [null, 'initial', 'outer:get iterator', 'outer:next', 'test', 'write saved',
    'inner object', 'inner:get iterator', 'inner:next', 'inner:read return', 'inner:call return',
    'outer:read return', 'outer:call return', 'done']) {
    for (const close of ['object', 'absent', 'primitive']) {
      assert.deepEqual(observe(emitted, second, value, fail, close), observe(original, second, value, fail, close));
      cases++;
    }
  }
}
console.log(JSON.stringify({cases}));
