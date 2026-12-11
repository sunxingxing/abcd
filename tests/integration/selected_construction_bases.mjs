// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));

function exercise(run, wrapped, kind, when, title) {
  const expected = ['render.get', 'parent'];
  if (wrapped) expected.push('title');
  expected.push('kind');
  if (kind !== 1) expected.push('kind');
  if (kind !== 0) {
    expected.push('when');
    if (when) expected.push('track');
  }
  expected.push('render.call');
  for (let fail = -1; fail < expected.length; ++fail) {
    const trace = [];
    const fault = {};
    const parent = {};
    const track = {};
    const result = {};
    const touch = event => {
      trace.push(event);
      if (trace.length === fail + 1) throw fault;
    };
    const owner = {
      get render() {
        touch('render.get');
        return function(actualParent, value) {
          assert.equal(this, owner);
          assert.equal(actualParent, parent);
          touch('render.call');
          if (wrapped) assert.equal(value.title, title ? 'active' : 'idle');
          const items = wrapped ? value.items : value;
          assert.equal(items.length, kind === 0 ? 0 : 1);
          if (kind !== 0) {
            const [item] = items;
            assert.deepEqual(Object.keys(item), ['icon', 'action', 'track']);
            assert.equal(item.icon, kind === 1 ? 'share' : 'edit');
            assert.equal(item.track, when ? track : undefined);
            assert.equal(item.action(), input);
          }
          return result;
        };
      },
    };
    const input = {
      get parent() {
        touch('parent');
        Object.defineProperty(owner, 'render', { value() { assert.fail('callee was reread'); } });
        return parent;
      },
      get title() { touch('title'); return title; },
      get kind() { touch('kind'); return kind; },
      get when() { touch('when'); return when; },
      get track() { touch('track'); return track; },
      share() { assert.equal(kind, 1); return this; },
      edit() { assert.equal(kind, 2); return this; },
    };
    if (fail < 0) {
      assert.equal(run(owner, input), result);
      assert.deepEqual(trace, expected);
    } else {
      assert.throws(() => run(owner, input), error => error === fault);
      assert.deepEqual(trace, expected.slice(0, fail + 1));
    }
  }
  return expected.length + 1;
}

function exerciseExposure(run, when) {
  let observed;
  const trace = [];
  const track = {};
  const input = {
    expose(item) {
      assert.equal(this, input);
      assert.deepEqual(Object.keys(item), ['icon', 'action']);
      observed = item;
      trace.push('expose');
    },
    get when() { trace.push('when'); return when; },
    get track() { trace.push('track'); return track; },
    share() { return this; },
  };
  const result = run(input);
  assert.equal(result.length, 2);
  assert.equal(result[0], observed);
  assert.equal(result[1], observed);
  assert.equal(observed.action(), input);
  assert.ok(Object.hasOwn(observed, 'track'));
  assert.equal(observed.track, when ? track : undefined);
  assert.deepEqual(trace, when ? ['expose', 'when', 'track'] : ['expose', 'when']);
}

function verify(module) {
  let cases = 0;
  for (const kind of [0, 1, 2]) for (const when of [false, true]) {
    cases += exercise(module.direct, false, kind, when, false);
    for (const title of [false, true]) cases += exercise(module.wrapped, true, kind, when, title);
  }
  for (const when of [false, true]) {
    exerciseExposure(module.expose, when);
    ++cases;
  }
  return cases;
}

const cases = verify(await load(process.argv[2]));
if (process.argv[3]) assert.equal(verify(await load(process.argv[3])), cases);
console.log(JSON.stringify({ cases, decompiled: Boolean(process.argv[3]) }));
