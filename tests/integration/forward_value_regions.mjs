// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const original = await load(process.argv[2]);
const emitted = process.argv[3] ? await load(process.argv[3]) : undefined;

function model(owner, neighbors) {
  const method = owner.check;
  const args = [];
  if (neighbors) args.push(owner.prefix);
  args.push(owner.list[0]?.name);
  if (neighbors) args.push(owner.list[1]?.name, owner.suffix);
  if (Reflect.apply(method, owner, args) && !owner.view) {
    owner.add(owner.list[0].name);
    if (owner.flag) return owner.view;
  } else if (!owner.visible) {
    return owner.view;
  }
  owner.refresh(owner.view);
  return owner.view;
}

function observe(run) {
  const cases = [];
  for (const neighbors of [false, true]) {
    for (const [first, second] of [[null, 'second'], ['first', undefined], ['first', 'second']]) {
      for (const flags of [
        [true, true, true, undefined], [true, false, true, undefined],
        [true, false, false, 'before'], [false, false, true, 'before'], [false, false, false, undefined],
      ]) {
        for (const replace of [false, true]) for (let faultAt = 0; faultAt <= 16; ++faultAt) {
          const [accept, flag, visible, initial] = flags;
          const trace = [];
          const fault = {};
          let view = initial;
          const event = (...values) => {
            trace.push(values);
            if (trace.length === faultAt) throw fault;
          };
          const item = name => name == null ? name : {get name() { event('name', name); return name; }};
          const items = {
            get 0() { event('index', 0); return item(first); },
            get 1() { event('index', 1); return item(second); },
          };
          const owner = {
            get check() {
              event('check getter');
              return function (...args) { event('check', this === owner, ...args); return accept; };
            },
            get list() {
              event('list');
              if (replace) Object.defineProperty(owner, 'check', {value() {
                event('wrong check'); return !accept;
              }, configurable: true});
              return items;
            },
            get prefix() { event('prefix'); return 'left'; },
            get suffix() { event('suffix'); return 'right'; },
            get view() { event('view'); return view; },
            get flag() { event('flag'); return flag; },
            get visible() { event('visible'); return visible; },
            get add() { event('add getter'); return function (name) {
              event('add', this === owner, name); view = name;
            }; },
            get refresh() { event('refresh getter'); return function (value) {
              event('refresh', this === owner, value); view = 'after';
            }; },
          };
          try { cases.push([trace, 'return', run(owner, neighbors)]); }
          catch (error) { cases.push([trace, 'throw', error === fault ? 'fault' : error.name]); }
        }
      }
    }
  }
  return cases;
}

const expected = observe(model);
const run = module => observe((owner, neighbors) => {
  const scene = new module.Scene();
  return neighbors ? scene.withNeighbors(owner) : scene.render(owner);
});
assert.deepEqual(run(original), expected);
if (emitted) assert.deepEqual(run(emitted), expected);
console.log(JSON.stringify({cases: expected.length, decompiled: !!emitted}));
