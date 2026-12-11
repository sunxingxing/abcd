// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle: `await` as a member-call argument. The callee getter
// runs before the awaited value settles; rejections and call failures are
// observed in order, inside and outside try.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
let log = [];
const observe = async path => {
  const mod = await load(path);
  const out = [];
  for (const fail of [false, true]) for (const kind of ['value', 'reject', 'thenable', 'rejectingThen', 'throwingThen', 'plain']) {
    const make = () => kind === 'value' ? Promise.resolve('v').then(v => { log.push('settled'); return v; }) :
        kind === 'reject' ? Promise.reject(new RangeError('r')) :
        kind === 'thenable' ? {then(resolve) { log.push('then'); resolve('t'); }} :
        kind === 'rejectingThen' ? {then(resolve, reject) { log.push('then reject'); reject(new RangeError('then')); }} :
        kind === 'throwingThen' ? {get then() { log.push('get then'); throw new SyntaxError('then'); }} : 'p';
    const x = {f() { log.push('call f'); return make(); }};
    const call = name => { log.push('get ' + name); return function (...args) { log.push(['call ' + name, args, this === o]); if (fail) throw new TypeError(name); return name; }; };
    const o = {get m() { return call('m'); }, get k() { return call('k'); }};
    for (const name of ['single', 'later', 'first', 'guarded', 'nested']) {
      log = [];
      let result;
      const arg = name === 'single' || name === 'guarded' ? x : make();
      try { result = ['value', await mod[name](o, arg)]; } catch (e) { result = ['throw', e.constructor.name]; }
      out.push([name, fail, kind, JSON.stringify(result), JSON.stringify(log)]);
    }
  }
  // Suspension must retain both the original callee and its receiver, even
  // when user code replaces the property before resumption.
  for (const name of ['single', 'later', 'first', 'guarded', 'nested']) {
    log = [];
    const o = {};
    for (const key of ['m', 'k']) Object.defineProperty(o, key, {
      configurable: true,
      get() {
        log.push('get ' + key);
        return function (...args) { log.push([key, this === o, args]); return key; };
      },
    });
    const x = {then(resolve) {
      log.push('resume');
      for (const key of ['m', 'k']) Object.defineProperty(o, key, {
        value() { log.push('replacement ' + key); return 'replacement'; },
      });
      resolve('v');
    }};
    const arg = name === 'single' || name === 'guarded' ? {f() { log.push('f'); return x; }} : x;
    const result = await mod[name](o, arg);
    out.push([name, 'replace', result, JSON.stringify(log)]);
  }
  // A failing callee lookup must prevent evaluation of the await operand.
  for (const name of ['single', 'guarded']) {
    log = [];
    const o = {get m() { log.push('get m'); throw new SyntaxError('lookup'); }};
    const x = {f() { log.push('unexpected operand'); return 1; }};
    let result;
    try { result = ['value', await mod[name](o, x)]; }
    catch (e) { result = ['throw', e.constructor.name]; }
    out.push([name, 'getter throws', result, JSON.stringify(log)]);
  }
  // Store references, like callees, are evaluated before suspension. Replacing
  // the base while awaiting must not redirect the setter to a different object.
  for (const fail of [false, true]) for (const reject of [false, true]) {
    log = [];
    const target = {set value(v) {
      log.push(['set', v, this === target]);
      if (fail) throw new TypeError('setter');
    }};
    let current = target;
    const o = {get target() { log.push('get target'); return current; }};
    const x = {then(resolve, rejected) {
      log.push('then');
      current = {set value(v) { log.push(['wrong target', v]); }};
      if (reject) rejected(new RangeError('await')); else resolve('v');
    }};
    let result;
    try { result = ['value', await mod.store(o, x)]; }
    catch (e) { result = ['throw', e.constructor.name]; }
    out.push(['store', fail, reject, result, JSON.stringify(log)]);
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
const first = original.findIndex((row, i) => JSON.stringify(row) !== JSON.stringify(emitted[i]));
assert.equal(first, -1, first < 0 ? '' : `${JSON.stringify(original[first])}\n${JSON.stringify(emitted[first])}`);
assert.equal(emitted.length, original.length);
console.log(JSON.stringify({cases: original.length}));
