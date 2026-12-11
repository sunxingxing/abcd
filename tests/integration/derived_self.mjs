// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for self-referencing derived classes: static fields
// evaluated with the inner binding, instances, prototypes and names.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const shape = o => o === undefined ? 'undefined' : [Object.getPrototypeOf(o)?.constructor?.name, JSON.stringify(o.args)];
const observers = {
  Plain: C => [C.kind, shape(C.make(7)), C.make(1) instanceof C, C.tag()],
  Tagged: C => [C.made, shape(C.make()), C.make() instanceof C],
  Two: C => [C.k, new C(5).m() === C],
  Early: C => [shape(C.inst), C.get() === C.inst, C.inst instanceof C],
};
const observe = async path => {
  const m = await load(path), out = {};
  for (const name of Object.keys(m).sort()) {
    assert.ok(observers[name], name);
    out[name] = [observers[name](m[name]), m[name].name, Object.getPrototypeOf(m[name]).name];
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: Object.keys(original).length}));
