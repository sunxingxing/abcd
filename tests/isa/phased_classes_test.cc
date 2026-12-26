// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/event_correspondence.h"
#include "node_evidence.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using isa_oracle::Json;
using std::string;

constexpr char kRuntime[] = R"js(
import {readFileSync} from 'node:fs';
const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const a = await load(process.argv[2]), b = await load(process.argv[3]);
const rows = [];
function encode(key, value) {
  if (value === undefined) return {type:'undefined'};
  if (typeof value === 'number' && !Number.isFinite(value)) return {type:'number', value:String(value)};
  if (Object.is(value, -0)) return {type:'number', value:'-0'};
  return value;
}
function make(m) {
  const C = m.make(), D = m.make();
  return [typeof C, C.name, C.length, C !== D, Object.getPrototypeOf(new C()) === C.prototype];
}
function captured(m, value) {
  const h = m.captured(value), read = h.read;
  return [read() === value, read.name, read.length, Object.hasOwn(read, 'prototype'),
          Object.getPrototypeOf(h).read === read];
}
function mutable(m, value) {
  const h = m.mutable(value), k = m.mutable(value);
  return [h.next(), h.next(), k.next(), h.constructor !== k.constructor];
}
function caught(m, value) {
  const h = m.caught(value), read = h.read;
  return [read() === value, h.constructor !== m.caught(value).constructor];
}
function escaped(m, fail) {
  const sentinel = new Error('callback failure'), log = [];
  let saved;
  const result = m.escaped(12, C => {
    saved = new C();
    log.push(['callback', saved.read()]);
    if (fail === true) throw sentinel;
  });
  return [typeof result, result === sentinel,
          typeof result === 'function' ? result() : result.constructor.name, saved.read(), log];
}
async function callback(m, name, mode) {
  const sentinel = new Error('user failure'), log = [];
  const cb = x => {
    log.push(['callback', x]);
    if (x === 1 && mode === 'reject') return Promise.reject(sentinel);
    if (x === 2 && mode === 'member-throw') throw sentinel;
    return Promise.resolve(x + 10);
  };
  try {
    const h = await m[name](cb);
    log.push(['created']);
    const on = h.on;
    const value = await on(2);
    log.push(['member', value]);
    return {kind: 'return', name: on.name, length: on.length, log};
  } catch (e) {
    return {kind: 'throw', error: e.constructor.name, user: e === sentinel,
            message: e === sentinel ? e.message : undefined, log};
  }
}
function generated(m, resume) {
  const sentinel = new Error('generator failure'), it = m.generated(15);
  const first = it.next(), read = first.value.read;
  const next = resume(it, sentinel);
  return [first.done, read(), next.done,
          typeof next.value === 'function' ? new next.value().read() :
              next.value === sentinel ? 'sentinel' : next.value,
          it.next().done];
}
async function concurrent(m, name) {
  const log = [];
  const cb = x => { log.push(x); return x; };
  const [h, k] = await Promise.all([m[name](cb), m[name](cb)]);
  h.on(4);
  k.on(5);
  return [h.constructor !== k.constructor, log];
}
async function moduleReader(m, reject) {
  const sentinel = new Error('module callback failure'), log = [];
  try {
    const h = await m.moduleReader(x => {
      log.push(x);
      return reject ? Promise.reject(sentinel) : x;
    });
    return ['return', h.read(), h.constructor !== (await m.moduleReader(x => x)).constructor, log];
  } catch (e) {
    return ['throw', e.constructor.name, e === sentinel, e === sentinel ? e.message : undefined, log];
  }
}
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  const auto text = cli_fixture::Read(emitted);
  Require(text.find("({});") == string::npos, "unexpected ({}); in " + emitted.string());
  std::ofstream runtime("observe.mjs", std::ios::binary);
  runtime << kRuntime;
  std::vector<string> labels;
  const auto add = [&](const string& fn, const string& args = "") {
    labels.push_back(fn + "(" + args + ")");
    runtime << "{ const args = [" << args << "]; rows.push([await " << fn << "(b, ...args), "
            << "await " << fn << "(a, ...args)]); }\n";
  };
  add("make");
  for (const auto* value : {"7", "undefined", "null", "{n: 4}"}) add("captured", value);
  for (const auto* value : {"0", "3", "21"}) add("mutable", value);
  for (const auto* value : {"undefined", "5", "{n: 3}", "new Error('caught')"}) add("caught", value);
  for (const auto* fail : {"false", "true", "'escape'"}) add("escaped", fail);
  for (const string name : {"'before'", "'after'"}) {
    for (const auto* mode : {"'ok'", "'reject'", "'member-throw'"}) add("callback", name + "," + mode);
  }
  add("generated", "it => it.next()");
  add("generated", "(it, error) => it.throw(error)");
  add("generated", "it => it.return(8)");
  for (const auto* name : {"'before'", "'after'"}) add("concurrent", name);
  for (const auto* reject : {"false", "true"}) add("moduleReader", reject);
  runtime << "console.log(JSON.stringify(rows, encode));\n";
  runtime.close();
  Require(runtime.good(), "cannot write observation module");
  const auto rows = Json::parse(RunChecked({node.string(), "observe.mjs",
                                           source.string(), emitted.string()}));
  Require(rows.is_array() && rows.size() == labels.size() && rows.size() >= 20,
          "incomplete observations: " + emitted.string());
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& pair = rows.at(i);
    const auto context = emitted.string() + " " + labels[i];
    Require(pair.is_array() && pair.size() == 2 && pair.at(0) == pair.at(1), context + ": " + pair.dump());
  }
  return rows.size();
}
}  // namespace

int main(int argc, char** argv) {
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/phased_classes",
                                      {"classes-O0.abc", "classes-O1.abc"}, Compare);
}
