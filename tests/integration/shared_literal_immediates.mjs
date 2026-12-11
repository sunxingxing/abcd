// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const [source, output] = process.argv.slice(2);
const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const reference = await load(source);
const actual = output ? await load(output) : reference;
assert.deepEqual(Object.keys(actual), Object.keys(reference));

const inputs = [[7, 3], [-0, 0], [Infinity, Infinity], [NaN, 9], ['12', '2'], [9n, 5n], [Symbol(), 1]];
function run(fn, values, boxed, throwAt) {
  const steps = [];
  const failure = {};
  const boxes = new WeakMap();
  function describe(value) {
    if (value === failure) return ['injected failure'];
    if (value instanceof Error) return ['error', value.name];
    if (value === null || typeof value !== 'object') return value;
    if (boxes.has(value)) return boxes.get(value);
    if (Array.isArray(value)) return value.map(describe);
    return Object.fromEntries(Object.entries(value).map(([key, item]) => [key, describe(item)]));
  }
  const step = event => {
    steps.push(event);
    if (steps.length === throwAt) throw failure;
  };
  const object = side => {
    const descriptors = {};
    for (const key of ['width', 'height', 'depth']) {
      descriptors[key] = {
        get() {
          step(['get', side, key]);
          if (!boxed) return values[side];
          const wrapper = {valueOf() { step(['coerce', side, key]); return values[side]; }};
          boxes.set(wrapper, ['boxed', side, key]);
          return wrapper;
        },
      };
    }
    return Object.defineProperties({}, descriptors);
  };
  const observe = (value, ...rest) => {
    step(['observe', describe(value), ...rest.map(describe)]);
    return value;
  };
  try {
    return [steps, ['return', describe(fn(object(0), object(1), observe))]];
  } catch (error) {
    return [steps, ['throw', describe(error)]];
  }
}

let cases = 0;
for (const name of Object.keys(reference)) for (const values of inputs) {
  for (const boxed of [false, true]) for (let throwAt = 0; throwAt <= 14; ++throwAt) {
    assert.deepEqual(run(actual[name], values, boxed, throwAt), run(reference[name], values, boxed, throwAt));
    ++cases;
  }
}
console.log(JSON.stringify({cases, decompiled: Boolean(output)}));
