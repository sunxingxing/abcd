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
function describe(v) {
  return v === null ? 'null' : typeof v === 'object' ? 'object' : typeof v === 'function' ? 'function' : v;
}
function observe(m, name, args, alternate, throwAt, replacement) {
  const log = [], sentinel = new Error('parent exception');
  function Alternate() {}
  function Parent(...values) {
    log.push(['parent', values.map(describe), new.target === Alternate]);
    if (throwAt && log.length === throwAt) throw sentinel;
    if (replacement) return {replacement:true};
  }
  const C = m[name], previous = Object.getPrototypeOf(C);
  Object.setPrototypeOf(C, Parent);
  try {
    const value = Reflect.construct(C, args, alternate ? Alternate : C);
    return {kind:'return', value:describe(value), keys:Object.keys(value),
            argumentIdentity:value === args[1], alternate:value instanceof Alternate,
            replacement:value.replacement === true, x:value.x, log};
  } catch (e) {
    return {kind:'throw', error:e.constructor.name, user:e === sentinel,
            message:e === sentinel ? e.message : undefined, log};
  } finally { Object.setPrototypeOf(C, previous); }
}
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  std::ofstream runtime("observe.mjs", std::ios::binary);
  runtime << kRuntime;
  std::vector<string> labels;
  std::vector<string> expected;
  const auto add = [&](const string& name, const string& args, const string& outcome,
                       const string& options = "false,0,false") {
    labels.push_back(name + " " + args + " " + options);
    expected.push_back(outcome);
    runtime << "{ const args = " << args << "; const run = m => observe(m,'" << name
            << "',args," << options << "); rows.push([run(a),run(b)]); }\n";
  };
  for (const string arg : {"'s'", "''", "false", "0", "null", "undefined", "{}", "() => 1"})
    add("StringBranch", "[" + arg + "]", arg.front() == '\'' ? "return" : "TypeError");
  for (const string name : {"BothBranches", "EarlyObject"})
    for (const string arg : {"true", "false", "0", "'s'"}) add(name, "[" + arg + "]", "return");
  for (const string init : {"false", "true"}) {
    const string implicit = init == "true" ? "return" : "ReferenceError";
    for (const string value : {"{v:1}", "() => 7", "undefined", "null", "0", "false", "'primitive'"}) {
      const bool object = value == "{v:1}" || value == "() => 7";
      add("ReturnValue", "[" + init + "," + value + "]",
          value == "undefined" ? implicit : object ? "return" : "TypeError");
    }
    for (const string name : {"BareReturn", "Fallthrough", "ReadThis"})
      add(name, "[" + init + "]", implicit);
  }
  const auto twice = labels.size();
  add("DoubleSuper", "[4]", "ReferenceError");
  add("DoubleSuper", "[4]", "Error", "false,2,false");
  for (int n : {0, 1, 2, 4})
    add("LoopSuper", "[" + std::to_string(n) + "]", n == 1 ? "return" : "ReferenceError");
  for (const string name : {"StringBranch", "BothBranches", "EarlyObject", "ReturnValue", "LoopSuper"}) {
    const string args = name == "StringBranch" ? "['s']" : name == "ReturnValue" ? "[true,undefined]" : "[1]";
    add(name, args, "return", "true,0,false");
    add(name, args, "Error", "false,1,false");
    add(name, args, "return", "false,0,true");
  }
  runtime << "console.log(JSON.stringify(rows, encode));\n";
  runtime.close();
  Require(runtime.good(), "cannot write observation module");
  const auto rows = Json::parse(RunChecked({node.string(), "observe.mjs",
                                           source.string(), emitted.string()}));
  Require(rows.is_array() && rows.size() == labels.size() && rows.size() >= 25,
          "incomplete observations: " + emitted.string());
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& pair = rows.at(i);
    const auto context = emitted.string() + " " + labels[i];
    Require(pair.is_array() && pair.size() == 2 && pair.at(0) == pair.at(1), context + ": " + pair.dump());
    const auto& original = pair.at(0);
    const auto& outcome = original.at("kind") == "throw" ? original.at("error") : original.at("kind");
    Require(outcome == expected.at(i), context + ": expected " + expected.at(i) + ", got " + outcome.dump());
    if (i == twice) Require(original.at("log").size() == 2, context + ": expected two parent calls");
  }
  return rows.size();
}
}  // namespace

int main(int argc, char** argv) {
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/derived_control",
                                      {"control-O0.abc", "control-O1.abc"}, Compare);
}
