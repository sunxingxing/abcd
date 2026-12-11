// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for optional member calls: every read, its count and
// order, the call receiver and arguments, short-circuit results and errors.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const describe = v => Array.isArray(v) ? v.map(describe) : typeof v === 'function' ? 'function' :
    v && typeof v === 'object' ? (v.label ?? 'object') : v;
const inputs = () => {
  const log = [];
  const traced = (label, target) => new Proxy(target, {get(t, k, r) {
    if (typeof k === 'symbol') return Reflect.get(t, k, r);
    log.push(`${label}.${String(k)}`); if (t.fail === k) throw new Error(`${label}.${String(k)}`); return Reflect.get(t, k, r);
  }});
  const result = {label: 'result', x: 'X', n(v) { log.push(['n', this === result, v]); return 'N'; }};
  const callable = function(...args) {
    log.push(['call', this?.label ?? typeof this, ...args]);
    return args[0] === 1 ? 'one' : args[0]?.label === 'a' && args[0].nullResult ? null : result;
  };
  const receiver = (m, extra = {}) => traced('o', {label: 'o', m, k: undefined, p: traced('p', {label: 'p', m}), dyn: m, ...extra});
  const argument = (extra = {}) => traced('a', {label: 'a', key: 'dyn', v: 'v', ...extra});
  return {log, cases: [
    [receiver(callable), argument()], [receiver(null), argument()], [receiver(undefined), argument()],
    [receiver(0), argument()], [receiver('str'), argument()], [receiver(callable, {fail: 'm'}), argument()],
    [receiver(callable, {k() { log.push(['k', this.label]); return 'K'; }}), argument()],
    [receiver(callable), argument({v: false})], [receiver(callable), argument({fail: 'key'})], [receiver(callable), argument({nullResult: true})], [receiver(function() { throw new RangeError('inner'); }), argument()]]};
};
const run = async (f, args, log) => {
  log.length = 0;
  let result;
  try { result = ['ok', describe(await f(...args))]; } catch (e) { result = ['throw', e.constructor === Error ? e.message : e.constructor.name]; }
  return [result, describe(log.slice())];
};
const observe = async path => {
  const m = await load(path), out = {};
  for (const name of Object.keys(m).filter(n => n !== 'Derived').sort()) {
    const {log, cases} = inputs(); out[name] = [];
    for (const args of cases) out[name].push(await run(m[name], args, log));
  }
  const d = new m.Derived(), log = [];
  out.derived = [d.viaSuper(1), d.viaThis(2)];
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
const source = await load(originalPath);
const mutants = [
  (o, a) => { const f = o.p.m; return f == null ? undefined : f.call(o, a); },
  (o, a) => { const f = o.p.m; return f == null ? undefined : o.p.m(a); },
  (o, a) => { const f = o.p.m; return f(a); },
];
for (const mutant of mutants) {
  const good = inputs(), bad = inputs();
  assert.notDeepEqual(await run(mutant, bad.cases[0], bad.log),
    await run(source.assigned, good.cases[0], good.log));
}
console.log(JSON.stringify({mutants: mutants.length, cases: Object.values(original).reduce((n, v) => n + v.length, 0)}));
