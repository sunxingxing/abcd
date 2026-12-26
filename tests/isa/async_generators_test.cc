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
async function consume(iterator) {
  const values = [];
  for await (const value of iterator) values.push(value);
  return values;
}
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  std::ofstream runtime("observe.mjs", std::ios::binary);
  runtime << kRuntime;
  std::vector<string> labels;
  const std::vector<std::vector<string>> plans{
      {"'next',undefined", "'next',undefined", "'next',undefined"},
      {"'next',undefined", "'throw',5", "'next',undefined"},
      {"'next',undefined", "'return',6", "'next',undefined"},
      {"'return',1"},
      {"'throw',2", "'next',undefined"},
      {"'next','x'", "'next','y'", "'next','z'"}};
  for (const string invocation : {"one()", "two(3)", "two(-1)"}) {
    for (const auto& plan : plans) {
      string label = invocation;
      runtime << "{ const drive = async m => { const it = m." << invocation << "; const out = [];\n";
      for (const auto& action : plan) {
        label += " " + action;
        const auto split = action.find(',');
        runtime << "try { const r = await it[" << action.substr(0, split) << "]("
                << action.substr(split + 1) << "); out.push([r.value,r.done]); }"
                   " catch (e) { out.push(['throw',e instanceof Error ? e.message : e]); }\n";
      }
      runtime << "return out; }; rows.push([await drive(b),await drive(a)]); }\n";
      labels.push_back(label);
    }
    runtime << "rows.push([await consume(b." << invocation << "),await consume(a." << invocation << ")]);\n";
    labels.push_back("for await " + invocation);
  }
  runtime << "console.log(JSON.stringify(rows, encode));\n";
  runtime.close();
  Require(runtime.good(), "cannot write observation module");
  const auto rows = Json::parse(RunChecked({node.string(), "observe.mjs",
                                           source.string(), emitted.string()}));
  Require(rows.is_array() && rows.size() == labels.size() && rows.size() > 15,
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
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/async_generators",
                                      {"basic-O0.abc", "basic-O1.abc"}, Compare);
}
