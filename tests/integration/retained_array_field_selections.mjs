// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';

const [source, emitted] = process.argv.slice(2);
const load = async path => import(`data:text/javascript;base64,${(await readFile(path)).toString('base64')}`);
const observe = async path => {
  let step;
  globalThis.GlobalBase = class { constructor() { step('super'); } };
  const {build, Derived, completeLiteral} = await load(path);
  const run = {build, derived: cfg => new Derived(cfg).options, completeLiteral};
  const output = [];
  for (const [name, execute] of Object.entries(run)) {
    for (const first of [false, true]) for (const second of [false, true]) for (const echo of [false, true]) {
      for (const failure of [null, 'super', 'first', 'second', 'observe', 'theme', 'a', 'b', 'c', 'tag']) {
        const trace = [];
        const originalError = new RangeError(failure);
        step = (label, result) => {
          trace.push(label);
          if (label === failure) throw originalError;
          return result;
        };
        const theme = {get a() { return step('a', 10); }, get b() { return step('b', 20); }, get c() { return step('c', 30); }};
        const cfg = {
          get first() { return step('first', first); }, get second() { return step('second', second); },
          get theme() { return step('theme', theme); },
          observe(cap) { trace.push(['observe receiver', this === cfg, cap]); step('observe'); },
        };
        let expectedGroup;
        globalThis.echoToken = echo ? (group) => {
          trace.push(['getter receiver', group === expectedGroup]);
          return step('tag', group.entries.join());
        } : undefined;
        let result;
        try {
          const array = execute(cfg);
          result = ['return', Object.keys(array), array.map(({label, group, style}) => {
            expectedGroup = group;
            const descriptor = Object.getOwnPropertyDescriptor(group, 'tag');
            return [label, style, Object.keys(group), group.kind, group.entries, Boolean(descriptor.get), group.tag];
          })];
        } catch (error) { result = ['throw', error === originalError, error.name, error.message]; }
        output.push({name, first, second, echo, failure, result, trace});
      }
    }
  }
  return output;
};

const expected = await observe(source);
if (emitted) assert.deepEqual(await observe(emitted), expected);
console.log(JSON.stringify({cases: expected.length, decompiled: Boolean(emitted)}));
