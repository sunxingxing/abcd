// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
import {pathToFileURL} from 'node:url';

const [, , path, mode, source] = process.argv;
const emitted = await import(pathToFileURL(path));
function iterable(log, name, close) {
  let first = true;
  return {
    [Symbol.iterator]() { return this; },
    next() {
      assert.equal(this[Symbol.iterator](), this);
      log.push(name + '.next');
      const done = !first;
      first = false;
      return {done, value: 7};
    },
    get return() {
      log.push(name + '.get');
      const owner = this;
      return function() {
        assert.equal(this, owner);
        log.push(name + '.close');
        return close();
      };
    },
  };
}
if (mode === 'outer_continue') {
  // The original ABC stores outer.return in the register previously
  // holding outer.next and jumps back to the indirect call through it.
  // A JS labelled continue would not execute that second close call.
  for (const take of [false, true]) {
    const log = [];
    const stream = name => iterable(log, name, () => ({done: true}));
    emitted.outerContinue(stream('x'), x => {
      assert.equal(x, 7);
      return stream('y');
    }, (x, y) => { log.push([x, y]); return take; });
    assert.deepEqual(log, ['x.next', 'y.next', [7, 7], ...(take ?
      ['y.get', 'y.close', 'x.get', 'x.close', 'x.close'] : ['y.next', 'x.next'])]);
  }
} else if (mode === 'mixed') {
  // The mutated false edge jumps directly to the 42 payload with the
  // iterator open. The true edge closes before testing the override.
  for (const test of [false, true]) for (const override of [false, true]) {
    const log = [];
    const result = await emitted.overrideFromFor(iterable(log, 'x', () => ({})), {
      test(x) { log.push(['test', x]); return test; },
      value(x) { log.push(['value', x]); return 9; },
    }, override);
    assert.equal(result, test && !override ? 9 : 42);
    assert.deepEqual(log, ['x.next', ['test', 7], ...(test ? [['value', 7]] : []),
      'x.get', 'x.close']);
  }
} else {
  assert.equal(mode, 'post_close_inner_catch');
  const original = await import('data:text/javascript;base64,' + (await readFile(source)).toString('base64'));
  async function observe(fn, route) {
    const log = [];
    const result = await fn(iterable(log, 'x', () => ({})), {
      initial: 1,
      test(x) { log.push(['test', x]); return route === 'return'; },
      other(x) { log.push(['other', x]); return route === 'break'; },
      value(x) { log.push(['value', x]); return x; },
      async step(x) { log.push(['step', x]); if (route.startsWith('throw')) throw 'fault'; },
      handle(x) { log.push(['handle', x]); return route === 'throw-handled'; },
      exhausted(x) { log.push(['exhausted', x]); return x + 1; },
      cleanup(x) { log.push(['cleanup', x]); return x + 10; },
      consume(x) { log.push(['consume', x]); },
      catch(error, x) { log.push(['catch', error, x]); return error; },
      done(x) { log.push(['done', x]); return x; },
    });
    return {result, log};
  }
  for (const route of ['return', 'break', 'step', 'throw', 'throw-handled'])
    assert.deepEqual(await observe(emitted.run, route), await observe(original.run, route), route);
}
