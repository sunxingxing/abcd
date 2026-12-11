// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for non-literal parameter defaults in try and async
// functions: which arguments trigger them, evaluation order against the body,
// where their exceptions go, and every function's `length`.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const show = value => {
  if (value instanceof Error) return `${value.name}`;
  if (typeof value === 'function') return 'function';
  return value === undefined ? 'undefined' : JSON.parse(JSON.stringify(value));
};
const observe = async path => {
  const mod = await load(path);
  const out = [];
  const record = async (name, run) => {
    let result;
    try { result = ['value', show(await run())]; }
    catch (error) { result = ['throw', show(error)]; }
    out.push([name, result, mod.take()]);
  };
  const lengths = ['callDefault', 'memberDefault', 'earlier', 'literalThenCall', 'callThenLiteral', 'trailing',
    'capturedDefault', 'throwsOutsideTry', 'objectDefault', 'arrowDefault', 'conditionalDefault', 'reassigned',
    'argumentsSeen', 'destructured', 'asyncCall', 'asyncThrows', 'asyncArrow'];
  out.push(['lengths', lengths.map(name => [name, mod[name].length]),
    mod.Methods.length, mod.Methods.prototype.run.length, mod.Methods.make.length,
    mod.Methods.prototype.later.length]);
  const argumentSets = [[], [undefined], [1], [1, undefined], [1, 2], [1, null], [1, 0], [1, 2, 3], [0], [1, undefined, 3], [1, 2, 3, 4]];
  for (const name of lengths) for (const args of argumentSets) {
    if (name === 'destructured' && args[1] === null) continue;
    await record(`${name}(${JSON.stringify(args)})`, () => mod[name](...args));
  }
  await record('arrow default result', () => mod.arrowDefault(2));
  await record('arrow default given', () => mod.arrowDefault(2, () => 'given'));
  await record('objectDefault fresh', () => {
    const a = mod.objectDefault(1), b = mod.objectDefault(1);
    return [a, b];
  });
  await record('destructured given', () => mod.destructured(1, {x: 5}));
  await record('destructured given y', () => mod.destructured(1, {x: 5, y: 6}));
  await record('destructured null', () => mod.destructured(1, null));
  for (const args of [[], [1], [1, 2], [1, undefined]]) {
    await record(`new Methods ${args.length}`, () => new mod.Methods(...args).v);
    await record(`run ${args.length}`, () => new mod.Methods('v').run(...args));
    await record(`static ${args.length}`, () => mod.Methods.make(...args));
    await record(`later ${args.length}`, () => new mod.Methods('v').later(...args));
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.equal(emitted.length, original.length);
for (let i = 0; i < original.length; ++i) assert.deepEqual(emitted[i], original[i], JSON.stringify(original[i]));
console.log(JSON.stringify({cases: original.length}));
