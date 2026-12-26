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
function run(m, name, args) {
  const trace = [];
  try { return {value:m[name](...args(trace)), trace}; }
  catch (e) { return {error:e.name, trace}; }
}
const object = (trace, prefix, n, throwAt) => new Proxy({}, {
  get(_, key) {
    if (typeof key !== 'string') return undefined;
    trace.push(key);
    if (key === throwAt) throw new RangeError(key);
    const i = Number(key.slice(prefix.length));
    return Number.isNaN(i) ? undefined : i * 3 + 1;
  }
});
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--stack-size=4096", "--check", emitted.string()});
  std::ofstream runtime("observe.mjs", std::ios::binary);
  runtime << kRuntime;
  std::vector<string> labels;
  const auto stem = source.stem().string();
  Require(stem == "typeof" || stem == "if" || stem == "else", source.string());
  const bool type = stem == "typeof";
  const string name = type ? "wideTypeof" : stem == "if" ? "bigIf" : "bigElse";
  const std::vector<string> operands = type
      ? std::vector<string>{"1", "'x'", "null", "undefined", "{}", "() => 0", "Symbol('s')", "1n", "true"}
      : std::vector<string>{"true", "false", "0", "1", "''", "'x'", "null"};
  for (const auto& operand : operands) {
    runtime << "{ const x = " << operand << ";\n";
    for (bool fail : {false, true}) {
      const string fault = fail ? (type ? "'p150'" : "'q7'") : "undefined";
      const string args = type ? "[object(t,'p',300," + fault + "),x]" : "[x,object(t,'q',50," + fault + ")]";
      runtime << "{ const args = t => " << args << "; rows.push([run(b,'" << name
              << "',args),run(a,'" << name << "',args)]); }\n";
      labels.push_back(name + " " + operand + " throwAt=" + fault);
    }
    runtime << "}\n";
  }
  runtime << "console.log(JSON.stringify([typeof a." << name << ",rows], encode));\n";
  runtime.close();
  Require(runtime.good(), "cannot write observation module");
  const auto report = Json::parse(RunChecked({node.string(), "--stack-size=4096", "observe.mjs",
                                           source.string(), emitted.string()}));
  Require(report.at(0) == "function", "missing original export " + name);
  const auto& rows = report.at(1);
  Require(rows.is_array() && rows.size() == labels.size() && rows.size() > 10,
          "incomplete observations: " + emitted.string());
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& pair = rows.at(i);
    const auto context = emitted.string() + " " + labels[i];
    Require(pair.is_array() && pair.size() == 2 && pair.at(0) == pair.at(1), context + ": proxy trace or result differs");
  }
  return rows.size();
}
}  // namespace

int main(int argc, char** argv) {
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/wide_ops",
                                      {"typeof-default.abc", "typeof-O0.abc", "typeof-O1.abc", "if-default.abc", "else-default.abc"}, Compare);
}
