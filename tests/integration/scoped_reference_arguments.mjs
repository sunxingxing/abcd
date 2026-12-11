// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const source = await load(process.argv[2]);
const emitted = process.argv[3] ? await load(process.argv[3]) : undefined;

function invoke(target, owner, operation) {
  const method = target.width;
  const args = [];
  if (operation === 'argumentsAroundSelection') args.push(owner.prefix);
  const selected = operation === 'disjunction'
    ? owner.config?.flag || Number(owner.config?.width) !== 0
    : owner.config?.width && Number(owner.config?.width) !== 0;
  args.push(selected ? Number(owner.config?.width) : 'auto');
  if (operation === 'argumentsAroundSelection') args.push(owner.suffix);
  return Reflect.apply(method, target, args);
}

const operations = ['conjunction', 'disjunction', 'argumentsAroundSelection', 'closure', 'loop'];
function observe(run) {
  const cases = [];
  for (const operation of operations) {
    for (const [flag, reads] of [
      [false, ['missing']], [false, ['null']], [false, [0]], [false, [false]],
      [false, ['zero']], [true, [7, 'zero']], [false, [7, 3, 'negativeZero']],
      [true, ['nan', 'coercion', null]], [false, [7, 'missing', 'coercion']],
    ]) {
      for (const replace of [false, true]) {
        for (let fail = 0; fail <= 12; ++fail) {
          const trace = [];
          const fault = {};
          let read = 0;
          const encode = value => value === fault ? 'fault' : Number.isNaN(value) ? 'NaN'
            : Object.is(value, -0) ? '-0' : value;
          const record = (...event) => {
            trace.push(event.map(encode));
            if (trace.length === fail) throw fault;
          };
          const target = {get width() {
            record('method');
            return function (...args) { record('call', this === target, ...args); return 'original'; };
          }};
          const rewrite = () => Object.defineProperty(target, 'width', {value(...args) {
            record('replacement', this === target, ...args); return 'changed';
          }, configurable: true});
          const owner = {
            get prefix() { record('prefix'); return 10; },
            get suffix() { record('suffix'); return 20; },
            get config() {
              record('config');
              if (replace) rewrite();
              const current = reads[read++ % reads.length];
              if (current === 'missing') return undefined;
              if (current === 'null') return null;
              return {
                get flag() { record('flag'); return flag; },
                get width() {
                  record('width');
                  if (current === 'coercion') return {valueOf() { record('coerce'); return 12; }};
                  if (current === 'negativeZero') return '-0';
                  if (current === 'zero') return '0';
                  return current;
                },
              };
            },
          };
          try { cases.push([trace, 'return', encode(run(operation, target, owner))]); }
          catch (error) { cases.push([trace, 'throw', encode(error)]); }
        }
      }
    }
  }
  return cases;
}

const expected = observe((operation, target, owner) => {
  if (operation === 'loop') {
    invoke(target, owner, operation);
    invoke(target, owner, operation);
  }
  return invoke(target, owner, operation);
});
const exercise = module => observe((operation, target, owner) => {
  if (operation === 'closure') return module.closure(target, owner)();
  return module[operation](target, owner, 3);
});
assert.deepEqual(exercise(source), expected);
if (emitted) assert.deepEqual(exercise(emitted), expected);
console.log(JSON.stringify({cases: expected.length, decompiled: !!emitted}));
