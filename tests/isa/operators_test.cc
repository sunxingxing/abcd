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
  if (typeof v === 'bigint') return 'bigint:' + v;
  if (typeof v === 'symbol') return 'symbol:' + v.description;
  if (typeof v === 'function') return 'function:' + v.name;
  if (Object.is(v, -0)) return '-0';
  if (typeof v === 'number' && Number.isNaN(v)) return 'NaN';
  if (Array.isArray(v)) return v.map(describe);
  if (v && typeof v === 'object') return 'object';
  return v;
}
function call(m, name, make) {
  const trace = [];
  const args = make(trace);
  try { return {value:describe(m[name](...args)), trace}; }
  catch (e) { return {error:e.name, trace}; }
}
const traced = (trace, label, value) => ({
  valueOf() { trace.push(label + '.valueOf'); return value; },
  toString() { trace.push(label + '.toString'); return String(value); }
});
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  std::ofstream runtime("observe.mjs", std::ios::binary);
  runtime << kRuntime;
  std::vector<string> labels;
  const auto add = [&](const string& name, const string& args) {
    runtime << "{ const make = t => " << args << "; rows.push([call(b,'" << name
            << "',make),call(a,'" << name << "',make)]); }\n";
    labels.push_back(name + " " + args);
  };
  const std::vector<string> scalars{
      "0", "-0", "1", "-1", "3", "31", "33", "2.5", "NaN", "Infinity", "-Infinity",
      "'7'", "''", "'x'", "true", "false", "null", "undefined", "5n", "-3n"};
  for (const auto& x : scalars)
    for (const auto& y : scalars) add("arith", "[" + x + "," + y + "]");
  for (const auto& x : scalars) add("arith", "[traced(t,'L'," + x + "),traced(t,'R',2)]");
  add("arith", "[Symbol('s'),1]");

  auto unary = scalars;
  unary.insert(unary.end(), {"Symbol('s')", "{}", "[]", "() => 0"});
  for (const auto& value : unary) {
    runtime << "{ const x = [" << value << "][0];\n";
    add("unary", "[x]");
    add("truthy", "[x]");
    runtime << "}\n";
  }
  add("unary", "[traced(t,'U',4)]");
  runtime << "const proto = {inherited:1}, own = Object.create(proto); own.own = 2;\n"
             "class C {} const c = new C();\n";
  for (const string key : {"'own'", "'inherited'", "'missing'", "0", "Symbol('k')"}) {
    runtime << "{ const k = " << key << ";\n";
    for (const string operands : {"own,Object", "c,C", "[1],Array"}) {
      runtime << "{ const [o,K] = [" << operands << "];\n";
      add("relation", "[k,o,K]");
      runtime << "}\n";
    }
    runtime << "}\n";
  }
  add("relation", "['x',1,Object]");
  add("relation", "['x',{},5]");
  add("relation", "['x',{},{[Symbol.hasInstance]:() => true}]");
  add("relation", "[traced(t,'K','own'),own,Object]");
  add("consts", "[]");

  runtime << "const sum = (...xs) => xs.reduce((p,q) => p+q,0);\n";
  for (const string xs : {"[]", "[1]", "[1,2,3]", "'abc'", "new Set([4,5])"}) {
    runtime << "{ const xs = " << xs << ";\n";
    add("spreadCall", "[sum,xs]");
    runtime << "}\n";
  }
  add("spreadCall", "[sum,5]");
  add("spreadCall", "[5,[]]");
  add("manyArgs", "[sum]");
  add("manyArgs", "[function() { return arguments.length; }]");
  add("manyArgs", "[null]");
  add("manyThis", "[{m(...xs) { return [this.tag,...xs]; }, tag:'self'}]");
  add("manyThis", "[{}]");
  add("manyThis", "[{get m() { t.push('get m'); return () => 1; }}]");
  add("named", "[]");
  for (const auto& x : scalars) add("dbg", "[" + x + "]");
  runtime << "console.log(JSON.stringify(rows, encode));\n";
  runtime.close();
  Require(runtime.good(), "cannot write observation module");
  const auto rows = Json::parse(RunChecked({node.string(), "observe.mjs",
                                           source.string(), emitted.string()}));
  Require(rows.is_array() && rows.size() == labels.size() && rows.size() > 500,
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
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/operators",
                                      {"basic-default.abc", "basic-O0.abc", "basic-O1.abc"}, Compare);
}
