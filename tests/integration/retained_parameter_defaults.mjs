// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for parameter defaults retained in the function body:
// `length`, which arguments trigger each default, order and independence.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const show = value => value === undefined ? 'undefined' : value;
const argumentSets = [[], [undefined], [1], [1, undefined], [1, null], [1, 0], [1, ''], [1, false], [1, 2], [1, 2, undefined], [1, undefined, 3], [1, 2, 3], [1, 2, 3, 4], [undefined, undefined, undefined], [1, 2, 3, undefined], [1, undefined, undefined, 4], [1, 2, null], [1, 2, 3, null], [null, null, null, null], [1, null, null], [1, 0, 0, 0], ['', '', '', '']];
const observe = async path => {
  const mod = await load(path);
  const out = [];
  const record = async (name, run) => {
    let result;
    try { result = ['value', JSON.stringify(run(), (_, v) => show(v))]; } catch (error) { result = ['throw', error.name]; }
    out.push([name, result, mod.take()]);
  };
  const fns = ['sameConstant', 'sameString', 'firstOnly', 'callThenConstant', 'constantThenCall', 'trailing', 'usesEarlier', 'seenArguments', 'reassigned', 'captured', 'arrow'];
  out.push(['lengths', fns.map(name => [name, mod[name].length]), mod.destructured.length, mod.Base.length, mod.Derived.length,
    mod.Base.prototype.method.length, mod.Base.build.length]);
  for (const name of fns) for (const args of argumentSets) await record(`${name}(${JSON.stringify(args)})`, () => mod[name](...args));
  for (const args of argumentSets) {
    await record(`new Base ${JSON.stringify(args)}`, () => new mod.Base(...args).v);
    await record(`new Derived ${JSON.stringify(args)}`, () => { const d = new mod.Derived(...args); return [d.v, d.d]; });
    await record(`method ${JSON.stringify(args)}`, () => new mod.Base('self').method(...args));
    await record(`static ${JSON.stringify(args)}`, () => mod.Base.build(...args));
  }
  for (const arg of [undefined, {}, {x: 1}, {x: 1, y: 2}, null, 5]) await record(`destructured ${JSON.stringify(arg)}`, () => mod.destructured('a', arg));
  await record('destructured omitted', () => mod.destructured('a'));
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.equal(emitted.length, original.length);
for (let i = 0; i < original.length; ++i) assert.deepEqual(emitted[i], original[i], JSON.stringify(original[i]));
console.log(JSON.stringify({cases: original.length}));
