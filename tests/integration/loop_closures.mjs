// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';

const sharedSource = execFileSync(process.argv[2], ['--shared-finally'], {encoding: 'utf8', timeout: 60_000});
assert.ok(!sharedSource.includes('INCOMPLETE'));
const {functions: sharedFamilies} = await import(`data:text/javascript;base64,${Buffer.from(sharedSource).toString('base64')}`);
assert.equal(sharedFamilies.length, 9);
const nestedSharedSource = execFileSync(process.argv[2], ['--shared-finally-nested'], {encoding: 'utf8', timeout: 60_000});
assert.ok(!nestedSharedSource.includes('INCOMPLETE'));
const {functions: nestedSharedFamilies} = await import(`data:text/javascript;base64,${Buffer.from(nestedSharedSource).toString('base64')}`);
assert.equal(nestedSharedFamilies.length, 9);
sharedFamilies.push(...nestedSharedFamilies);
for (const [index, capture] of sharedFamilies.entries()) {
  const catchParent = index % 3 === 1, saved = [], cells = [{}, Symbol('cell')];
  let iteration = 0;
  capture(() => iteration < cells.length, () => {
    const value = cells[iteration++];
    if (catchParent) throw value;
    return value;
  }, (get, set) => saved.push({get, set}));
  assert.equal(saved.length, cells.length);
  for (const [cellIndex, child] of saved.entries()) {
    for (const pending of [undefined, null, Symbol('pending'), {}])
      for (const getThrows of [false, true]) for (const cleanupThrows of [false, true]) {
        const log = [], cleanupError = {}, result = {};
        let didThrow = false, returned, thrown;
        try {
          returned = child.get(function () {
            assert.equal(this, undefined); log.push('get'); if (getThrows) throw pending;
          }, function (cell) {
            assert.equal(this, undefined); assert.equal(cell, cells[cellIndex]); log.push('cleanup');
            if (cleanupThrows) throw cleanupError;
          }, function () { assert.equal(this, undefined); log.push('after'); return result; });
        } catch (error) { didThrow = true; thrown = error; }
        assert.deepEqual(log, getThrows || cleanupThrows ? ['get', 'cleanup'] : ['get', 'cleanup', 'after']);
        assert.equal(didThrow, getThrows || cleanupThrows);
        assert.equal(didThrow ? thrown : returned, cleanupThrows ? cleanupError : getThrows ? pending : result);
      }
    const changed = {};
    child.set(changed); cells[cellIndex] = changed;
  }
  // Escaped children retain distinct cells, including writes through siblings.
  for (const [i, child] of saved.entries()) child.get(() => {}, cell => assert.equal(cell, cells[i]), () => {});
}

const source = execFileSync(process.argv[2], ['--emit'], {encoding: 'utf8', timeout: 60_000});
assert.ok(!source.includes('INCOMPLETE'));
const {functions} = await import(`data:text/javascript;base64,${Buffer.from(source).toString('base64')}`);
assert.equal(functions.length, 72);
const outerSource = execFileSync(process.argv[2], ['--outer-transfer'], {encoding: 'utf8', timeout: 60_000});
assert.ok(!outerSource.includes('INCOMPLETE'));
const {functions: outerFamilies} = await import(`data:text/javascript;base64,${Buffer.from(outerSource).toString('base64')}`);
assert.equal(outerFamilies.length, 18);
const catchSource = execFileSync(process.argv[2], ['--outer-catch'], {encoding: 'utf8', timeout: 60_000});
assert.ok(!catchSource.includes('INCOMPLETE'));
const {functions: catchFamilies} = await import(`data:text/javascript;base64,${Buffer.from(catchSource).toString('base64')}`);
assert.equal(catchFamilies.length, 18);
for (const [index, capture] of catchFamilies.entries()) {
  const stop = Math.floor(index / 3) % 2 === 1;
  for (const fails of [() => false, () => true, (o, n) => o === 1 && n === 1,
    (o, n) => (o + n) % 2 === 1]) {
    for (const collectThrows of [false, true]) {
      const saved = [], log = [], expected = [], caught = [], escape = {};
      const values = [[undefined, Symbol('caught')], [{}, -0], [3n, null]];
      let outer = -1, inner = -1, escaped = false;
      try {
        assert.equal(capture(() => {
          ++outer; inner = -1; log.push(['outer', outer]); return outer < 3;
        }, () => {
          ++inner; log.push(['inner', outer, inner]); return inner < 2;
        }, () => {
          log.push(['run', outer, inner]);
          if (fails(outer, inner)) throw values[outer][inner];
        }, (get, set) => {
          log.push(['collect', outer, inner]);
          assert.ok(Object.is(get(), values[outer][inner]));
          saved.push({get, set});
          if (collectThrows) throw escape;
        }, () => log.push(['after', outer])), undefined);
      } catch (error) {
        assert.equal(error, escape); escaped = true;
      }
      outerLoop: for (let o = 0; o <= 3; ++o) {
        expected.push(['outer', o]);
        if (o === 3) break;
        for (let n = 0; n <= 2; ++n) {
          expected.push(['inner', o, n]);
          if (n === 2) break;
          expected.push(['run', o, n]);
          if (fails(o, n)) {
            caught.push(values[o][n]); expected.push(['collect', o, n]);
            if (stop || collectThrows) break outerLoop;
            continue outerLoop;
          }
        }
        expected.push(['after', o]);
      }
      assert.deepEqual(log, expected);
      assert.equal(escaped, collectThrows && caught.length !== 0);
      assert.equal(saved.length, caught.length);
      for (let i = saved.length - 1; i >= 0; --i) {
        assert.ok(Object.is(saved[i].get(), caught[i]));
        const replacement = {iteration: i};
        assert.equal(saved[i].set(replacement), undefined); caught[i] = replacement;
        for (let j = 0; j < saved.length; ++j) assert.ok(Object.is(saved[j].get(), caught[j]));
      }
    }
  }
}
// File-backed captured children execute their own exception-bearing nested
// loops after the parent's per-iteration/per-catch environments have escaped.
for (const [index, capture] of outerFamilies.entries()) {
  const stop = Math.floor(index / 3) % 2 === 1;
  const catchOnly = index % 3 === 1, normalParent = index % 3 === 2;
  for (const parentFailure of ['none', 'all', 'alternating']) {
    if (normalParent && parentFailure !== 'none') continue;
    const saved = [], cells = [], initial = [Symbol('cell'), {}, -0];
    let iteration = 0;
    capture(() => iteration < initial.length, () => {
      const i = iteration++;
      const fails = parentFailure === 'all' || (parentFailure === 'alternating' && i % 2 === 1);
      if (!catchOnly || fails) cells.push(initial[i]);
      if (fails) throw initial[i];
      return initial[i];
    }, (get, set) => saved.push({get, set}));
    assert.equal(saved.length, cells.length);
    const read = child => child.get(() => false, () => false, () => {}, () => {}, () => {});
    for (let i = saved.length - 1; i >= 0; --i) {
      for (const fails of [() => false, () => true, (o, n) => o === 1 && n === 1]) {
        const log = [], expected = [];
        let outer = -1, inner = -1;
        const result = saved[i].get(() => {
          ++outer; inner = -1; log.push(['outer', outer]); return outer < 3;
        }, () => {
          ++inner; log.push(['inner', outer, inner]); return inner < 2;
        }, () => {
          log.push(['run', outer, inner]);
          const value = {cell: i, outer, inner};
          assert.equal(saved[i].set(value), undefined); cells[i] = value;
          if (fails(outer, inner)) throw {};
        }, () => log.push(['body', outer, inner]), () => log.push(['after', outer]));
        assert.ok(Object.is(result, cells[i]));
        // Independent expected control path, including a successful inner
        // iteration before a later catch exits the enclosing loop.
        outerLoop: for (let o = 0; o <= 3; ++o) {
          expected.push(['outer', o]);
          if (o === 3) break;
          for (let n = 0; n <= 2; ++n) {
            expected.push(['inner', o, n]);
            if (n === 2) break;
            expected.push(['run', o, n]);
            if (fails(o, n)) {
              if (stop) break outerLoop;
              continue outerLoop;
            }
            expected.push(['body', o, n]);
          }
          expected.push(['after', o]);
        }
        assert.deepEqual(log, expected);
        for (let j = 0; j < saved.length; ++j) assert.ok(Object.is(read(saved[j]), cells[j]));
      }
    }
  }
}
// Hoisting the cell out of the loop, snapshotting the initial callable, or
// losing the catch write all break these post-return identity assertions.
for (const [index, capture] of functions.entries()) {
const catchOnly = index % 3 === 1, normalParent = index % 3 === 2;
for (const rounds of [0, 1, 2, 5]) {
  for (const failure of ['none', 'all', 'alternating']) {
    if (normalParent && failure !== 'none') continue;
    const values = [undefined, Symbol('cell'), {cell: true}, -0, 3n];
    const getters = [], setters = [], expected = [];
    let next = 0, run = 0;
    const result = capture(function() {
      assert.equal(this, undefined);
      return next++ < rounds;
    }, function() {
      assert.equal(this, undefined);
      const iteration = run++;
      const value = values[iteration];
      const throws = failure === 'all' || (failure === 'alternating' && iteration % 2);
      if (!catchOnly || throws) expected.push(value);
      if (throws) throw value;
      return value;
    }, function(getter, setter) {
      assert.equal(this, undefined);
      assert.equal(typeof getter, 'function');
      assert.equal(typeof setter, 'function');
      assert.equal(getter(), expected[getters.length]);
      getters.push(getter);
      setters.push(setter);
    });
    assert.equal(result, undefined);
    assert.equal(next, rounds + 1);
    assert.equal(run, rounds);
    assert.equal(getters.length, expected.length);
    assert.equal(new Set(getters).size, expected.length);
    // Read in reverse and twice, after every original environment was popped.
    for (let i = getters.length - 1; i >= 0; --i) {
      assert.equal(getters[i](), expected[i]);
      assert.equal(getters[i](), expected[i]);
    }
    const replacements = getters.map((_, iteration) => ({iteration}));
    for (let i = 0; i < setters.length; ++i) {
      assert.equal(setters[i](replacements[i]), undefined);
      for (let j = 0; j < getters.length; ++j)
        assert.equal(getters[j](), j <= i ? replacements[j] : expected[j]);
    }
  }
}
const saved = [], stop = {stop: true}, value = {value: true};
let calls = 0;
assert.throws(() => capture(() => true, () => {
  ++calls;
  if (normalParent) return value;
  throw value;
}, (getter, setter) => {
  saved.push({getter, setter});
  throw stop;
}), error => error === stop);
assert.equal(calls, 1);
assert.equal(saved.length, 1);
assert.equal(saved[0].getter(), value);
saved[0].setter(stop);
assert.equal(saved[0].getter(), stop);
if (normalParent) {
  let collected = false;
  assert.throws(() => capture(() => true, () => { throw value; }, () => { collected = true; }),
    error => error === value);
  assert.equal(collected, false);
}
}
