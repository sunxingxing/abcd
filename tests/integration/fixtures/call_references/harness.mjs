// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

const [file, mode] = process.argv.slice(2);
const log = [];
let version = 0;
const make = tag => function (...v) { log.push(`call ${tag} ${this === globalThis.obj} [${v}]`); return v.length; };
globalThis.obj = {
  get f() {
    log.push('get f');
    if (mode === 'lookup-throw') throw globalThis.sentinel;
    return make('f' + version);
  },
  get nf() { log.push('get nf'); return 5; },
};
globalThis.k = () => { log.push('key'); return 'f'; };
globalThis.H = () => { log.push('H'); return 'h'; };
if (mode) Object.defineProperty(globalThis, 'H', {get() {
  log.push('predicate');
  if (mode === 'predicate-throw') throw globalThis.sentinel;
  return mode !== 'predicate-false';
}});
globalThis.R = v => { log.push('R'); version++; Object.defineProperty(globalThis.obj, 'f', {value: make('replaced')}); return v; };
globalThis.x = { get g() {
  log.push('get g');
  if (globalThis.boom || mode === 'arm-throw') throw globalThis.sentinel;
  return { h: 7 };
} };
globalThis.sentinel = { sentinel: true };
globalThis.P = { [Symbol.toPrimitive]() { log.push('prim'); return 'p'; } };
globalThis.Q = { [Symbol.toPrimitive]() { log.push('prim-throw'); throw globalThis.sentinel; } };
globalThis.G = v => {
  log.push('G ' + v);
  if (mode === 'argument-throw') throw globalThis.sentinel;
  if (mode === 'rewrite') Object.defineProperty(globalThis.obj, 'f', {value: make('replaced')});
  if (mode === 'replace-receiver') globalThis.obj = {f: make('replacement receiver')};
  return v;
};
let m, error = null;
try { m = await import(file); } catch (e) { error = e === globalThis.sentinel ? 'sentinel' : e.constructor.name; }
const receiverCases = [];
if (m?.nullishReceiver) {
  const runCase = async (call, mode) => {
    const events = [];
    const sentinel = {};
    const makeReceiver = name => ({
      get inner() {
        events.push(`get ${name}`);
        if (mode === 'inner-error') throw sentinel;
        return function () { events.push(`call ${name} ${this === saved[name]}`); return name; };
      },
    });
    const saved = Object.fromEntries(['source', 'fallback', 'other'].map(name => [name, makeReceiver(name)]));
    const outer = {
      get f() {
        events.push('get outer');
        if (mode === 'outer-error') throw sentinel;
        if (mode === 'noncallable') return 1;
        return function (value) { events.push(`call outer ${this === outer}`); return value; };
      },
    };
    const source = {
      get value() {
        events.push('get source');
        if (mode === 'source-error') throw sentinel;
        if (mode === 'rewrite') Object.defineProperty(outer, 'f', {value() { events.push('replacement'); }});
        if (mode === 'null' || mode === 'fallback-error') return null;
        if (mode === 'undefined') return undefined;
        return mode === 'false' ? false : saved.source;
      },
      get other() { events.push('get other fallback'); return saved.other; },
      async fetch() { events.push('fetch'); return 'fetched'; },
    };
    const key = () => { events.push('key'); return 'inner'; };
    const effect = () => {
      events.push('fallback effect');
      if (mode === 'fallback-error') throw sentinel;
      return saved.other;
    };
    const input = call === m.loopReceiver ? (function* () {
      try { events.push('next'); yield source; }
      finally { events.push('close'); }
    })() : source;
    const extra = call === m.computedReceiver ? key : call === m.caughtFallback ? effect : saved.other;
    try {
      const result = await call(outer, input, saved.fallback, extra);
      const value = result === sentinel ? 'caught sentinel' : result instanceof Error ? result.name : result;
      return {events, value};
    } catch (e) {
      return {events, error: e === sentinel ? 'sentinel' : e.name};
    }
  };
  for (const call of [m.nullishReceiver, m.caughtReceiver, m.computedReceiver, m.distinctFallbacks, m.threeOutcomes,
    m.propertyFallback, m.caughtFallback, m.loopReceiver]) {
    for (const mode of ['normal', 'null', 'undefined', 'false', 'rewrite', 'noncallable', 'outer-error', 'source-error', 'inner-error', 'fallback-error']) {
      receiverCases.push(await runCase(call, mode));
    }
  }
}
console.log(JSON.stringify({error, exports: m ? Object.fromEntries(Object.keys(m).sort().map(k => [k, m[k]])) : null, log, receiverCases}));
