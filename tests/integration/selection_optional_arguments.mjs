// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for optional chains whose base is a conditional or a
// short-circuit, used as call arguments. Callee reads, base reads, the
// optional member reads and the calls are logged in order.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const mod = await load(path);
  const out = [];
  let log = [];
  const TAG = Symbol('name');
  const show = (key, v) => v && typeof v === 'object' && TAG in v ? `<${v[TAG]}>` : typeof v === 'function' ? '<function>' : v;
  const object = name => ({
    [TAG]: name,
    get size() { log.push([name, 'size']); return name; },
    get x() { log.push([name, 'x']); return name === 'empty' ? undefined : object(name + '.x'); },
    get f() { log.push([name, 'f']); return function(...args) { log.push([name, 'call f', args, this === undefined]); return name; }; },
    get k() { log.push([name, 'k']); return 'key'; },
  });
  const values = () => [null, undefined, 0, '', object('a'), object('empty')];
  const read = (name, v) => ({get v() { log.push(['read', name]); return v; }});
  for (const fail of [false, true]) for (const c of [true, false]) for (let i = 0; i < 6; ++i) for (let j = 0; j < 6; ++j) {
    const receiver = {
      get m() { log.push('get m'); return (...args) => { log.push(['call m', args]); if (fail) throw new Error('call'); return {n: (...rest) => { log.push(['call n', rest]); return 'n'; }}; }; },
      get p() { log.push('get p'); return receiver; },
    };
    // Engine TypeError messages quote source text; only their type is compared.
    const run = async (name, ...args) => {
      let result;
      try { result = ['value', await mod[name](...args)]; } catch (e) { result = ['throw', e.constructor.name, e.constructor === Error ? e.message : '']; }
      out.push([name, fail, c, i, j, JSON.stringify(result, show), JSON.stringify(log, show)]);
      log = [];
    };
    const a = () => values()[i], b = () => values()[j];
    await run('direct', receiver, c, a(), b());
    await run('deep', receiver, a(), b());
    await run('method', receiver, a(), b());
    await run('element', receiver, a(), b(), 'k');
    await run('negated', receiver, c, a(), b());
    await run('chosen', receiver, a(), b());
    await run('chained', receiver, a(), b(), b(), a());
    await run('plain', a(), b());
    await run('directAsync', receiver, c, a(), b());
    await run('methodTry', receiver, a(), b());
    await run('chainedAsync', receiver, a(), b(), b(), a());
    await run('negatedTry', receiver, c, a(), b());
    await run('direct', receiver, read('c', c).v, read('a', a()).v, read('b', b()).v);
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
const first = original.findIndex((row, i) => JSON.stringify(row) !== JSON.stringify(emitted[i]));
assert.equal(first, -1, first < 0 ? '' : `${JSON.stringify(original[first])}\n${JSON.stringify(emitted[first])}`);
assert.equal(emitted.length, original.length);
console.log(JSON.stringify({cases: original.length}));
