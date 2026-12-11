// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for classes whose static (and instance) accessors are
// installed after a dead prototype read and the class's own environment
// store: accessor descriptors, own property order, getter/setter behaviour
// through the class binding, and static method interplay.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const describe = object => Object.getOwnPropertyNames(object).map(key => {
  const d = Object.getOwnPropertyDescriptor(object, key);
  return [key, typeof d.get, typeof d.set, 'value' in d ? typeof d.value : '-', d.enumerable, d.configurable];
});
const observe = async path => {
  const m = await load(path), out = [];
  const run = (label, f) => {
    let result;
    try { result = f(); } catch (e) { result = ['throw', e.constructor.name]; }
    out.push([label, result]);
  };
  for (const name of ['Config', 'Mixed', 'OnlySetter']) {
    run(`${name}-static`, () => describe(m[name]));
    run(`${name}-prototype`, () => describe(m[name].prototype));
    run(`${name}-name`, () => m[name].name);
  }
  run('normal', () => m.Config.normal);
  run('elder', () => m.Config.elder);
  run('level', () => { m.Config.level = 4; return [m.Config.base, m.Config.elder]; });
  run('add', () => [m.Mixed.add('a'), m.Mixed.add('b'), m.Mixed.count]);
  run('self', () => { const x = new m.Mixed(); x.self = 'q'; return [x.self, x.tag]; });
  run('setter', () => { m.OnlySetter.value = 9; return [m.OnlySetter.seen, m.OnlySetter.value]; });
  run('replace', () => { const C = m.Config; Object.defineProperty(C, 'base', {value: 1}); return C.elder; });
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
