// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
function compare(a, b) {
  if (!a || !b) return false;
  if (a.id !== b.id) return true;
  const read = (object, key) => {
    const size = object.size;
    return size === null || size === undefined ? undefined : size[key];
  };
  if (read(a, 'width') !== read(b, 'width')) return true;
  return read(a, 'height') !== read(b, 'height');
}

function observe(fn) {
  const observations = [];
  const shapes = [null, undefined, [0, 0], [0, 1], [1, 0]];
  for (const a of shapes) for (const b of shapes)
  for (const sameId of [true, false]) for (const absent of [null, 'left', 'right'])
  for (let failAt = 0; failAt <= 10; ++failAt) {
    const trace = [], fault = {};
    const touch = event => {
      trace.push(event);
      if (trace.length === failAt) throw fault;
    };
    const input = (side, size, id) => absent === side ? null : {
      get id() { touch([side, 'id']); return id; },
      get size() {
        touch([side, 'size']);
        if (size === null || size === undefined) return size;
        return {
          get width() { touch([side, 'width']); return size[0]; },
          get height() { touch([side, 'height']); return size[1]; },
        };
      },
    };
    const left = input('left', a, 0), right = input('right', b, sameId ? 0 : 1);
    let result;
    try { result = ['return', fn(left, right)]; }
    catch (error) { result = ['throw', error === fault ? 'fault' : error.name]; }
    observations.push([trace, result]);
  }
  return observations;
}

const [original, recovered] = await Promise.all(process.argv.slice(2).map(load));
const different = observe(compare);
const matches = observe((a, b) => !!a && !!b && !compare(a, b));
for (const module of [original, recovered]) {
  assert.deepEqual(observe(module.different), different);
  assert.deepEqual(observe(module.matches), matches);
}
assert.notDeepEqual(observe((a, b) => {
  if (!a || !b) return false;
  const width = a.size?.width !== b.size?.width;
  return a.id !== b.id || width || a.size?.height !== b.size?.height;
}), different);
assert.notDeepEqual(observe((a, b) => {
  if (!a || !b) return false;
  return a.id !== b.id || a.size?.width !== b.size?.width;
}), different);
console.log(JSON.stringify({cases: different.length + matches.length}));
