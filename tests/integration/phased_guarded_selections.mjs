// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle: optional chains on a TDZ-checked captured binding and
// after a TDZ-checked captured argument, inside try and async functions.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
let log = [];
const value = (name, fail) => ({get n() { log.push(['get n', name]); if (fail) throw new RangeError('n'); return name + '.n'; }});
const observe = async path => {
  const mod = await load(path);
  const out = [];
  for (const fail of [false, true]) for (const ev of [null, undefined, 0, value('a', false), value('b', true)]) {
    const L = {
      get e() { log.push('get e'); return (...args) => { log.push(['call e', args]); if (fail) throw new TypeError('e'); return 'r'; }; },
      get error() { log.push('get error'); return (...args) => { log.push(['call error', args]); if (fail) throw new TypeError('error'); return 'r'; }; },
    };
    const holder = mod.holder(); holder.set(ev);
    const direct = mod.direct(L);
    const cases = [['on', () => holder.on(L)], ['later', () => holder.later(L)], ['tagged', () => mod.tagged(L).on(ev)],
        ['direct', () => direct.on(ev)], ['directLater', () => direct.later(ev)]];
    for (const [name, run] of cases) {
      log = [];
      let result;
      try { result = ['value', await run()]; } catch (e) { result = ['throw', e.constructor.name]; }
      out.push([name, fail, String(ev && 'n'), JSON.stringify(result), JSON.stringify(log)]);
    }
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
const first = original.findIndex((row, i) => JSON.stringify(row) !== JSON.stringify(emitted[i]));
assert.equal(first, -1, first < 0 ? '' : `${JSON.stringify(original[first])}\n${JSON.stringify(emitted[first])}`);
assert.equal(emitted.length, original.length);
console.log(JSON.stringify({cases: original.length}));
