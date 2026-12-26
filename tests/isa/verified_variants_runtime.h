// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <stdexcept>
#include <string>

namespace verified_variants {
// Generate a straight-line observation program for one side of a differential.
// Node supplies native values, identities, errors and proxy traps only.
inline std::string Runtime(const std::string& kind) {
  std::string program = R"js(
import {readFileSync} from 'node:fs';
import vm from 'node:vm';
import {pathToFileURL} from 'node:url';
const [file, side] = process.argv.slice(2);
const observations = [];
function snapshot(value) {
  if (Array.isArray(value)) return ['array', Array.from(value, snapshot)];
  if (value === null) return ['null'];
  if (typeof value === 'object')
    return ['object', Object.fromEntries(Object.keys(value).map(k => [k, snapshot(value[k])]))];
  if (Object.is(value, -0)) return ['number', '-0'];
  return [typeof value, String(value)];
}
function observe(fn, args) {
  try { return {value:fn(...args)}; }
  catch (e) { return {error:[e.name,e.message]}; }
}
function record(value) { observations.push(snapshot(value)); }
const result = {observations};
)js";
  if (kind == "constructed") {
    program += R"js(
const text = "'use strict';\n" + readFileSync(file,'utf8').replace(/^export \{\};?\s*$/gm,'');
function access(kind) {
  const trace = [];
  const input = kind === 'null' ? null : new Proxy({}, {
    get(target,key) {
      trace.push(['get',key]);
      if (kind === 'throw') throw new RangeError('get');
      return 17;
    },
    set(target,key,value) {
      trace.push(['set',key,value]);
      if (kind === 'throw') throw new RangeError('set');
      return kind !== 'false';
    }
  });
  const context = vm.createContext({input});
  let error;
  try { vm.runInContext(text, context); } catch (e) { error = [e.name,e.message]; }
  record({trace,error});
}
)js";
    for (const std::string mode : {"value", "throw", "null", "false"})
      program += "access('" + mode + "');\n";
  } else {
    program += R"js(
const ns = await import(side === 'original'
  ? 'data:text/javascript;base64,' + readFileSync(file).toString('base64') : pathToFileURL(file));
)js";
    if (kind == "wide-new") {
      program += R"js(
function construct(throws) {
  const log = [];
  const C = function(...xs) {
    log.push(xs);
    if (throws) throw new RangeError('constructor');
    this.args = xs;
  };
  const outcome = observe(ns.wideNew,[C]);
  record({log,result:outcome.error ?? outcome.value.args});
}
construct(false);
construct(true);
)js";
    } else if (kind == "wide-super") {
      program += R"js(
const array = new ns.WideArray();
record([Array.from(array), ns.WideArray.length]);
result.length = array.length;
result.arrayBase = Object.getPrototypeOf(Object.getPrototypeOf(array)) === Array.prototype;
)js";
    } else if (kind == "expressions") {
      program += R"js(
function indexed(fn,fail) {
  const log = [];
  const input = new Proxy({}, {get(target,key) {
    log.push(key);
    if (key === fail) throw new SyntaxError('indexed');
    return key;
  }});
  record({result:observe(fn,[input]),log});
}
function coerce(fn) {
  const log = [];
  const left = {valueOf() { log.push('left'); return 2; }};
  const right = {valueOf() { log.push('right'); throw new TypeError('right'); }};
  record({result:observe(fn,[left,right]),log});
}
)js";
      for (const std::string name : {"xor", "power"})
        for (const auto* left : {"0", "-0", "NaN", "2", "-1", "3n", "undefined", "null", "Symbol('x')"})
          for (const auto* right : {"0", "2", "-1", "2n", "undefined"})
            program += "record(observe(ns." + name + ",[" + left + "," + right + "]));\n";
      for (const std::string name : {"indexed", "indexed16"})
        for (const auto* fail : {"undefined", "'0'", "'200'", "'65535'", "'65536'", "'4294967295'", "'139'"})
          program += "indexed(ns." + name + "," + fail + ");\n";
      for (const std::string name : {"xor", "power"}) program += "coerce(ns." + name + ");\n";
    } else {
      throw std::invalid_argument("unhandled fixture " + kind);
    }
  }
  return program + "console.log(JSON.stringify(result));\n";
}
}  // namespace verified_variants
