// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

namespace recovery_variants {
// Node executes the supplied programs and reports observations. All verdicts,
// including the negative controls, belong to the C++ driver.
inline constexpr char kRuntime[] = R"js(
import vm from 'node:vm';
import {readFileSync, writeFileSync} from 'node:fs';
import {createRequire} from 'node:module';
const acorn = createRequire(import.meta.url)('internal/deps/acorn/acorn/dist/acorn');
const [original, emitted, kind, mutant] = process.argv.slice(2);

function source(path) {
  let text = readFileSync(path, 'utf8');
  const tokens = [...acorn.tokenizer(text, {ecmaVersion:'latest', sourceType:'module'})];
  for (let i = tokens.length - 1; i > 0; --i) {
    const token = tokens[i];
    if (tokens[i-1].type.label === 'import' && token.value === 'lazy')
      text = text.slice(0, token.start) + text.slice(token.end);
  }
  return text;
}
const imports = [];
async function load(text) {
  const context = vm.createContext({}), dependencies = new Map();
  const module = new vm.SourceTextModule(text, {context});
  await module.link(name => {
    const index = Number(name.match(/m(\d+)/)?.[1]);
    imports.push([name, Number.isInteger(index)]);
    const dep = new vm.SyntheticModule(['x'], function() { this.setExport('x', index); }, {context});
    dependencies.set(index, dep);
    return dep;
  });
  await module.evaluate();
  return {ns:module.namespace, dependencies};
}

// Preserve distinctions lost by JSON.stringify, including bigint vs number,
// undefined vs null, NaN and negative zero. Snapshot arrays on each read.
function snapshot(x) {
  if (Array.isArray(x)) return ['array', Array.from(x, snapshot)];
  if (x === null) return ['null'];
  if (typeof x === 'object')
    return ['object', Object.fromEntries(Object.keys(x).map(k => [k, snapshot(x[k])]))];
  if (typeof x === 'number' && Object.is(x, -0)) return ['number','-0'];
  return [typeof x, String(x)];
}
function call(fn, args) {
  try { return {value:fn(...args)}; }
  catch (e) { return {error:[e.name, e.message]}; }
}
const text = source(emitted);
writeFileSync('adapted.mjs', text);
const a = await load(text), b = await load(source(original));
const pairs = [];
let control = null;
function observe(run) { pairs.push([snapshot(run(a.ns)), snapshot(run(b.ns))]); }

if (kind === 'property-wide') {
  for (const fail of ['none','get','set','key']) observe(ns => {
    const log = [], saved = {};
    const key = {[Symbol.toPrimitive]() {
      log.push('key');
      if (fail === 'key') throw new SyntaxError('key');
      return 'selected';
    }};
    const o = new Proxy(saved, {
      get(t,k) {
        log.push(['get', k]);
        if (fail === 'get') throw new RangeError('get');
        return t[k];
      },
      set(t,k,v) {
        log.push(['set', k, v]);
        if (fail === 'set') throw new TypeError('set');
        t[k] = v;
        return true;
      }
    });
    return {result:call(ns.read, [o,key,9]), log};
  });
} else if (kind.startsWith('super-')) {
  function run(ns, fail) {
    const log = [], receiver = {marker:9, p:'wrong-base'};
    let n = 0;
    const proto = {get p() {
      log.push(['get', this === receiver]);
      if (++n === fail) throw new RangeError('getter');
      return this.marker;
    }};
    Object.setPrototypeOf(ns.B.prototype, proto);
    return {result:call(ns.B.prototype.m.bind(receiver), []), log};
  }
  for (const fail of [0,1,75,151]) observe(ns => run(ns, fail));
  const changed = await load(source(mutant));
  control = [snapshot(run(changed.ns, 0)), snapshot(run(b.ns, 0))];
} else if (kind.startsWith('module-')) {
  const read = ns => kind.startsWith('module-sendable') ? new ns.C().m() : ns.read();
  observe(read);
  if (a.dependencies.size) {
    for (const [id,value] of [[259,undefined],[258,5n],[257,null]]) {
      a.dependencies.get(id).setExport('x', value);
      b.dependencies.get(id).setExport('x', value);
      observe(read);
    }
    const before = snapshot(read(a.ns));
    a.dependencies.get(259).setExport('x', 'wrong');
    control = [snapshot(read(a.ns)), before];
  }
} else if (kind === 'method-accessor') {
  observe(ns => {
    const trace = [], object = {get p() { trace.push('p'); return 1; }};
    const C = ns.f(object), instance = new C();
    instance.p = 99;
    return {value:instance.p, trace, descriptor:Object.getOwnPropertyDescriptor(C.prototype,'p').enumerable};
  });
  for (const fail of [1,75,150]) observe(ns => {
    let n = 0;
    const trace = [], object = {get p() {
      trace.push(++n);
      if (n === fail) throw new RangeError('get');
    }};
    return {result:call(ns.f, [object]), trace};
  });
} else if (kind === 'iterator-return') {
  for (const values of [[],[0],[0,2],[1,2]])
    for (const closeFail of [false,true])
      for (const nextFail of [-1,0,1]) observe(ns => {
        const trace = [];
        let index = 0;
        const iterable = {[Symbol.iterator]() {
          trace.push('iterator');
          return {
            next() {
              trace.push(['next',index]);
              if (index === nextFail) throw new RangeError('next');
              return index < values.length ? {value:values[index++], done:false} : {done:true};
            },
            return() {
              trace.push('close');
              if (closeFail) throw new TypeError('close');
              return {done:true};
            }
          };
        }};
        const object = {get p() { trace.push('prefix'); return 1; }};
        return {result:call(ns.f, [object,iterable]), trace};
      });
} else if (kind === 'bigint') {
  observe(ns => ns.values());
  for (const x of [0n,1n,-1n,10n,123456789012345678901234567890n,0,NaN,null,undefined,Symbol('x')])
    for (const name of ['add','divide']) observe(ns => call(ns[name], [x]));
  for (const name of ['add','divide']) observe(ns => {
    const trace = [], value = {[Symbol.toPrimitive]() {
      trace.push('convert');
      throw new URIError('convert');
    }};
    return {result:call(ns[name], [value]), trace};
  });
  const changed = await load(source(mutant));
  control = [snapshot(call(changed.ns.add, [1n])), snapshot(call(b.ns.add, [1n]))];
}
console.log(JSON.stringify({imports, pairs, control}));
)js";
}  // namespace recovery_variants
