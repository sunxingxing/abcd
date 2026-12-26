// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

namespace module_entry {
// Node supplies module evaluation, identity observations and side effects.
// Each invocation has its own global object and module cache.
inline constexpr char kPrelude[] = R"js(
import {pathToFileURL} from 'node:url';
const [file, ...args] = process.argv.slice(1);
const load = () => import(pathToFileURL(file));
const report = value => console.log(JSON.stringify(value));
)js";

inline constexpr char kLoader[] = R"js(
import {readFileSync} from 'node:fs';
import vm from 'node:vm';
const [binding,callee,mode] = args;
const entry = () => { throw Error('the initializer should never be re-invoked'); };
const exceptional = Error('observed failure');
const reached = [];
const context = vm.createContext({[callee](value) {
  reached.push(value === entry);
  if (mode === 'fail' && reached.length === 2) throw exceptional;
  return reached.length;
}});
if (mode !== 'missing') Object.defineProperty(context, binding, {value:entry});
const module = new vm.SourceTextModule(readFileSync(file,'utf8'), {context});
const imports = [];
await module.link(name => { imports.push(name); });
let outcome = 'returned';
try { await module.evaluate(); }
catch (error) { outcome = error === exceptional ? 'observer' : 'threw:' + error.name; }
const values = [];
if (mode !== 'missing') values.push(module.namespace.first);
if (mode === 'success') values.push(module.namespace.second);
report({outcome,reached,values,imports});
)js";

inline constexpr char kReentry[] = R"js(
let entry, count = 0, effects = 0;
const identities = [];
globalThis.observe = fn => {
  if (entry) identities.push(fn === entry);
  entry = fn;
  return ++count !== 2;
};
globalThis.effect = () => ++effects;
await load();
const trace = [effects];
const first = entry();
trace.push(effects);
const second = entry();
const same = second === entry;
trace.push(effects);
const failure = Error('stop');
globalThis.observe = () => { throw failure; };
let propagated = false;
try { entry(); } catch (error) { propagated = error === failure; }
trace.push(effects);
report({identities,trace,undefinedResult:first === undefined,same,propagated});
)js";

inline constexpr char kSaved[] = R"js(
const log = [];
function saved(n) { log.push(['call', this === receiver]); return n + 1; }
globalThis.receiver = {get method() { log.push('get'); return saved; }};
globalThis.argument = fn => {
  log.push(['arg', fn === saved]);
  Object.defineProperty(receiver, 'method', {value:null});
  return 3;
};
const result = (await load()).result;
report({result,log});
)js";

inline constexpr char kShared[] = R"js(
globalThis.hits = 0;
globalThis.marker = new Error('read');
let outcome = 'returned';
try { await load(); } catch (error) { outcome = error === marker ? 'marker' : 'other'; }
report({outcome,hits});
)js";

inline constexpr char kPhased[] = R"js(
const observed = [];
globalThis.observe = fn => {
  observed.push(fn);
  if (observed.length === 2) { fn(); throw Error('after write'); }
};
const mod = await load();
report({count:observed.length,distinct:observed[0] !== observed[1],value:mod.value});
)js";

inline constexpr char kReadWrite[] = R"js(
let read, write, entry;
const trace = [];
globalThis.observe = fn => {
  if (!entry) { entry = fn; return; }
  if (!read) {
    read = fn;
    let referenceError = false;
    try { read(); } catch (error) { referenceError = error instanceof ReferenceError; }
    trace.push(referenceError);
    return;
  }
  write = fn;
  write();
  trace.push(read());
};
const mod = await load();
trace.push(mod.value,read());
write();
trace.push(mod.value,read());
report(trace);
)js";
}  // namespace module_entry
