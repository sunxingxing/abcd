// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const source = await load(process.argv[2]);
const emitted = process.argv[3] ? await load(process.argv[3]) : undefined;
const mapDescriptor = Object.getOwnPropertyDescriptor(globalThis, 'Map');

function model(method, owner, runtime, value) {
  const constructor = method === 'buildMap' ? globalThis.Map : owner.Factory;
  const args = [];
  if (method === 'construct') args.push(owner.first);
  const rows = [[0, 'fixed']];
  rows.push([1, owner.detail?.title ?? '']);
  rows.push([2, owner.header.extra?.title ?? '']);
  const get = runtime.get;
  const input = value?.label ?? '';
  const selected = Reflect.apply(get, runtime, [input]);
  rows.push([3, selected ?? '']);
  args.push(rows);
  if (method === 'construct') args.push(owner.last);
  return Reflect.construct(constructor, args);
}

function observe(run) {
  const rows = [];
  for (const method of ['buildMap', 'construct']) {
    for (const [detail, extra, label] of [
      [null, undefined, null], ['a', 'b', 'c'], [0, false, 0], [undefined, '', ''],
    ]) {
      for (const result of [null, undefined, 0, false, 'result']) {
        for (const replace of [false, true]) for (let fail = 0; fail <= 15; ++fail) {
          const trace = [], fault = {};
          const touch = (...args) => {
            trace.push(args);
            if (trace.length === fail) throw fault;
          };
          function originalConstructor(...args) {
            touch('construct', new.target === originalConstructor, ...args);
            this.args = args;
          }
          function replacement() { touch('wrong constructor'); }
          const runtime = {get get() {
            touch('get method');
            return function (input) { touch('call', this === runtime, input); return result; };
          }};
          const maybeTitle = (name, title) => title === null ? null : {get title() {
            touch(name + ' title'); return title;
          }};
          const owner = {
            get Factory() { touch('factory'); return originalConstructor; },
            get first() { touch('first'); return 'first'; },
            get last() { touch('last'); return 'last'; },
            get detail() {
              touch('detail');
              if (replace) {
                Object.defineProperty(globalThis, 'Map', {value: replacement, configurable: true});
                Object.defineProperty(owner, 'Factory', {value: replacement, configurable: true});
              }
              return maybeTitle('detail', detail);
            },
            get header() { touch('header'); return {get extra() {
              touch('extra'); return maybeTitle('extra', extra);
            }}; },
          };
          const value = label === null ? null : {get label() {
            touch('label');
            if (replace) Object.defineProperty(runtime, 'get', {value() { touch('wrong get'); }});
            return label;
          }};
          try {
            Object.defineProperty(globalThis, 'Map', {get() {
              touch('map'); return originalConstructor;
            }, configurable: true});
            rows.push([trace, 'return', run(method, owner, runtime, value).args]);
          } catch (error) {
            rows.push([trace, 'throw', error === fault ? 'fault' : error.name]);
          } finally {
            Object.defineProperty(globalThis, 'Map', mapDescriptor);
          }
        }
      }
    }
  }
  return rows;
}

const expected = observe(model);
const exercise = module => observe((method, ...args) => module[method](...args));
assert.deepEqual(exercise(source), expected);
if (emitted) assert.deepEqual(exercise(emitted), expected);
console.log(JSON.stringify({cases: expected.length, decompiled: !!emitted}));
