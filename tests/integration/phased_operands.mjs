// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for conditional call operands followed by later
// operands inside try bodies: the order of every read and call, receivers,
// arguments, results, caught and rejected errors must match.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const inputs = () => {
  const log = [];
  const traced = (name, target) => new Proxy(target, {get(t, k, r) {
    log.push(`${name}.${String(k)}`); if (t.fail === k) throw new Error(`${name}.${String(k)}`); return Reflect.get(t, k, r);
  }});
  const receiver = fail => traced('o', {fail, n: 7, init(...args) { log.push(['init', this === undefined, ...args]); return args.length; },
    q(x) { log.push(['q', x]); return x; }, get p() { return traced('p', {init(...args) { log.push(['p.init', ...args]); return 9; }}); }});
  const argument = (c, fail) => traced('a', {c, fail, v: 'v', w: 'w'});
  return {log, cases: [
    [receiver(), argument(true)], [receiver(), argument(0)], [receiver(), argument(null)],
    [receiver(), argument({g() { log.push('g'); return 'G'; }})], [receiver(), argument(true, 'v')],
    [receiver(), argument(undefined, 'c')], [receiver('init'), argument(true)], [receiver(), argument(1, 'w')]]};
};
// Each side builds fresh inputs: objects and functions are compared by kind.
const describe = v => Array.isArray(v) ? v.map(describe) : typeof v === 'function' ? 'function' :
    v instanceof Error ? ['caught', v.constructor.name, v.constructor === Error ? v.message : ''] :
    v && typeof v === 'object' ? 'object' : v;
const observe = async path => {
  const m = await load(path), out = {};
  for (const name of Object.keys(m).sort()) {
    const {log, cases} = inputs(); out[name] = [];
    for (const args of cases) {
      log.length = 0;
      let result;
      try { result = await m[name](...args); result = ['ok', result]; } catch (e) { result = ['throw', e.constructor === Error ? e.message : e.constructor.name]; }
      out[name].push(describe([result, log.slice()]));
    }
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: Object.values(original).reduce((n, v) => n + v.length, 0)}));
