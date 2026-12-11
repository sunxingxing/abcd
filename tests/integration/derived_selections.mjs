// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for conditional call arguments that read `this` in a
// derived constructor after super(): the callee getter, every `this` property
// getter and the call must keep their order.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const describe = v => typeof v === 'function' ? 'fn' : typeof v === 'bigint' ? `${v}n` : v !== null && typeof v === 'object' ? 'obj' : v;
const observe = async path => {
  const m = await load(path), out = [], log = [];
  const logger = {
    get info() { log.push('get info'); return (...a) => log.push(['info', ...a.map(describe)]); },
    get set() { log.push('get set'); return (...a) => log.push(['set', ...a.map(describe)]); },
  };
  const define = (proto, name, value) => Object.defineProperty(proto, name,
      {configurable: true, get() { log.push(`get ${name}`); if (value === 'throw') throw new Error(name); return value; }});
  const values = [undefined, null, 0, 'v', {id: () => 'I', f: () => 'F'}, 'throw'];
  for (const [name, Class] of Object.entries({Optional: m.Optional, Choice: m.Choice, Nullish: m.Nullish}))
    for (const first of values) for (const second of values) {
      for (const key of ['r', 's', 'a', 'v', 'b']) delete m.Base.prototype[key];
      define(m.Base.prototype, 'b', 'B');
      define(m.Base.prototype, 'r', first); define(m.Base.prototype, 'a', first);
      define(m.Base.prototype, 's', second); define(m.Base.prototype, 'v', second);
      log.length = 0; let result;
      try { new Class(logger, 'seed'); result = 'ok'; } catch (e) { result = ['throw', e instanceof TypeError ? 'TypeError' : e.message]; }
      out.push([name, describe(first), describe(second), result, log.slice()]);
    }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: original.length}));
