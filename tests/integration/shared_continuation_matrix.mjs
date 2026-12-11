// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [tool, fixtures, name, optimization] = process.argv.slice(2);
const fixture = JSON.parse(readFileSync(join(fixtures, 'manifest.json'))).scenarios[name];
const variant = fixture.fixtures.find(entry => entry.optimization === Number(optimization));
const digest = bytes => createHash('sha256').update(bytes).digest('hex');
const load = bytes => import(`data:text/javascript;base64,${bytes.toString('base64')}`);
const failure = Object.freeze({site: 'event'});
const bodyError = Object.freeze({site: 'body'});
const closeError = Object.freeze({site: 'close'});
const payload = Object.freeze({site: 'result'});
const capture = (trace, action) => {
  try { return {trace, returned: true, value: action()}; }
  catch (value) { return {trace, returned: false, value}; }
};

function routes(fn, mode, rounds, failAt) {
  const trace = [];
  return capture(trace, () => fn(mode, rounds, (site, left, right) => {
    trace.push([site, left, right]);
    if (trace.length === failAt) throw failure;
    if (site === 'outer-tail' || site === 'early') return payload;
    return left + (right ?? 1);
  }));
}

function tags(fn, outer, inner, pattern, failAt) {
  const trace = [];
  const push = (...entry) => {
    trace.push(entry);
    if (trace.length === failAt) throw failure;
  };
  return capture(trace, () => fn(outer, inner, (i, j) => {
    push('choose', i, j);
    return pattern[(i + j) % pattern.length];
  }, (site, ...args) => {
    push(site, ...args);
    if (site === 'return' || site === 'outer-tail') return payload;
    return args.at(-1) + 1;
  }));
}

function iterators(fn, items, mode, closing, failSite) {
  const trace = [];
  let index = 0;
  const xs = {
    [Symbol.iterator]() {
      trace.push(['iterator']);
      return iterator;
    },
  };
  const iterator = {
    next() {
      assert.equal(this, iterator);
      trace.push(['next']);
      if (failSite === 'next') throw failure;
      return index < items.length ? {done: false, value: items[index++]} : {done: true};
    },
    get return() {
      assert.equal(this, iterator);
      trace.push(['close:get']);
      if (closing === 'missing') return undefined;
      if (closing === 'get-throw') throw closeError;
      return function () {
        assert.equal(this, iterator);
        trace.push(['close:call']);
        if (closing === 'call-throw') throw closeError;
        return closing === 'primitive' ? 1 : {};
      };
    },
  };
  return capture(trace, () => fn(xs, mode, (site, value) => {
    trace.push([site, value]);
    if (site === failSite) throw failure;
    return site === 'body-throw' ? bodyError : payload;
  }));
}

function callbacks(fn, mode, retain, failSite) {
  const trace = [];
  const retained = [];
  let state = 7;
  const event = (site, ...args) => {
    trace.push([site, ...args]);
    if (failSite === site) throw failure;
  };
  const probe = {
    get left() { assert.equal(this, probe); event('lookup', 'left'); return read('left'); },
    get middle() { assert.equal(this, probe); event('lookup', 'middle'); return read('middle'); },
    get right() { assert.equal(this, probe); event('lookup', 'right'); return read('right'); },
    when(key, fn) {
      assert.equal(this, probe);
      event('register', key);
      if (retain) retained.push(fn);
      else fn();
    },
    tail(readState) {
      assert.equal(this, probe);
      event('tail', readState());
      return payload;
    },
  };
  const read = site => function (readState) {
    assert.equal(this, probe);
    event(site, readState());
  };
  const result = capture(trace, () => fn(probe, mode, () => state));
  if (result.returned) {
    for (const value of [11, 19]) {
      state = value;
      for (const callback of retained) {
        try { callback.call({}); }
        catch (error) { assert.equal(error, failure); trace.push(['callback:throw']); }
      }
    }
  }
  return result;
}

function iterations(fn, count, chooseArrow, failSite) {
  const trace = [];
  const outer = {};
  const caller = {};
  const probe = {
    choose(i) {
      trace.push(['choose', i]);
      if (failSite === 'choose') throw failure;
      return (i % 2 === 0) === chooseArrow;
    },
    tail(i, total) {
      trace.push(['tail', i, total]);
      if (failSite === 'tail') throw failure;
      return total + i + 1;
    },
    read(kind, i, total, receiver) {
      assert.equal(this, probe);
      trace.push([kind, i, total, receiver === outer ? 'outer' : receiver === caller ? 'caller' : 'unknown']);
      if (failSite === 'read') throw failure;
      return payload;
    },
  };
  return capture(trace, () => {
    const saved = fn.call(outer, probe, count);
    assert.equal(saved.length, count);
    for (let pass = 0; pass < 2; pass++) {
      for (let index = saved.length - 1; index >= 0; index--) {
        try { assert.equal(saved[index].call(caller), payload); }
        catch (error) { assert.equal(error, failure); trace.push(['callback:throw']); }
      }
    }
    return payload;
  });
}

function* configs() {
  if (name === 'loopRoutes') {
    for (const mode of [0, 1, 2, 3, 4, 5]) for (const rounds of [0, 1, 3])
      for (let failAt = 0; failAt <= 8; failAt++) yield [mode, rounds, failAt];
  } else if (name === 'taggedLoops') {
    for (const outer of [0, 1, 3]) for (const inner of [0, 1, 3])
      for (const pattern of [[0], [1], [2], [3], [4], [4, 0, 2], [4, 4, 1], [4, 4, 3]])
        for (const failAt of [0, 1, 2, 3, 5, 9]) yield [outer, inner, pattern, failAt];
  } else if (name === 'iteratorFinally') {
    for (const items of [[], [7], [7, 9]]) for (const mode of [0, 1, 2, 3])
      for (const closing of ['object', 'missing', 'get-throw', 'call-throw', 'primitive']) {
        for (const site of [undefined, 'next', 'zero', 'one', 'two', 'body-throw', 'inside-tail'])
          yield [items, mode, closing, site];
        // On an original throw, cleanup runs at the exceptional dispatch.
        // A normal-return cleanup that throws uses separate protected copies.
        if (items.length && mode === 3) yield [items, mode, closing, 'cleanup'];
      }
  } else if (name === 'whenCallback') {
    for (const mode of [0, 1, 2]) for (const retain of [false, true])
      for (const site of [undefined, 'register', 'lookup', 'left', 'middle', 'right', 'tail'])
        yield [mode, retain, site];
  } else if (name === 'iterationCapture') {
    for (const count of [0, 1, 2, 4]) for (const chooseArrow of [false, true])
      for (const site of [undefined, 'choose', 'tail', 'read']) yield [count, chooseArrow, site];
  }
}

const observers = {loopRoutes: routes, taggedLoops: tags, iteratorFinally: iterators,
  whenCallback: callbacks, iterationCapture: iterations};
const observe = observers[name];
function checkReference(original) {
  if (name === 'loopRoutes') {
    assert.deepEqual(observe(original, 1, 2, 0).trace.slice(-2),
      [['loop-tail', 22, 13], ['outer-tail', 35, 13]]);
    assert.deepEqual(observe(original, 4, 1, 0).trace.at(-1), ['early', 21, undefined]);
  } else if (name === 'taggedLoops') {
    assert.deepEqual(observe(original, 2, 2, [0], 0).trace,
      [['choose', 0, 0], ['choose', 1, 0], ['outer-tail', 0]]);
    assert.deepEqual(observe(original, 2, 2, [1], 0).trace,
      [['choose', 0, 0], ['outer-tail', 0]]);
  } else if (name === 'iteratorFinally') {
    const thrown = observe(original, [7], 3, 'call-throw');
    assert.equal(thrown.value, bodyError);
    assert.deepEqual(thrown.trace.slice(-3), [['close:get'], ['close:call'], ['cleanup', 3]]);
    assert.equal(observe(original, [7], 1, 'call-throw').value, closeError);
    assert.equal(observe(original, [7], 3, 'call-throw', 'cleanup').value, failure);
  } else if (name === 'whenCallback') {
    assert.deepEqual(observe(original, 1, true).trace,
      [['register', 1], ['tail', 7], ['lookup', 'middle'], ['middle', 11], ['lookup', 'middle'], ['middle', 19]]);
  } else if (name === 'iterationCapture') {
    assert.deepEqual(observe(original, 3, true).trace.slice(-3),
      [['arrow', 2, 6, 'outer'], ['function', 1, 6, 'caller'], ['arrow', 0, 6, 'outer']]);
  }
}

const source = readFileSync(join(fixtures, `${name}.js`));
assert.equal(digest(source), fixture.source_sha256);
const original = (await load(source))[name];
checkReference(original);
const abc = join(fixtures, `${name}-O${optimization}.abc`);
assert.equal(digest(readFileSync(abc)), variant.sha256);
const scratch = mkdtempSync(join(tmpdir(), 'abcd-shared-continuation-'));
const out = join(scratch, 'output');
let skipped = false;
try {
  const run = spawnSync(tool, [abc, out, '--value-source'], {encoding: 'utf8', timeout: 60_000});
  assert.equal(run.status, 0, run.stderr);
  const manifest = JSON.parse(readFileSync(join(out, 'manifest.json')));
  const record = manifest.records.find(entry => entry.entity === variant.entity);
  let emitted, cases = 0;
  if (record.source_complete) {
    emitted = (await load(readFileSync(join(out, record.source))))[name];
    assert.equal(typeof emitted, 'function');
  } else {
    assert.ok(variant.unproved, JSON.stringify(record));
    assert.equal(record.source_status, 3);
    for (const [key, expected] of Object.entries(variant.unproved))
      assert.deepEqual(record.source_failure[key], expected, key);
    skipped = true;
  }
  for (const inputs of configs()) {
    const expected = observe(original, ...inputs);
    if (emitted) {
      const actual = observe(emitted, ...inputs);
      const scenario = JSON.stringify(inputs);
      assert.deepEqual(actual.trace, expected.trace, scenario);
      assert.equal(actual.returned, expected.returned, scenario);
      if (expected.value instanceof TypeError) assert.ok(actual.value instanceof TypeError, scenario);
      else assert.equal(actual.value, expected.value, scenario);
    }
    cases++;
  }
  assert.ok(cases > 0);
  console.log(JSON.stringify({name, optimization, reference_cases: cases,
    decompiled_comparisons: skipped ? 0 : cases, unproved: skipped ? variant.unproved : undefined}));
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
if (skipped) process.exitCode = 77;
