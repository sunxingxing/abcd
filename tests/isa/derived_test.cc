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
function construct(m, name, args, viaReflect, base) {
  const C = m[name];
  try {
    const v = viaReflect ? Reflect.construct(C, args, class extends C {}) : new C(...args);
    return [Object.getPrototypeOf(Object.getPrototypeOf(v)) ===
            (viaReflect ? C.prototype : Object.getPrototypeOf(C.prototype)),
            v instanceof C, Array.isArray(v), v.length, v.xs, v.n, Object.keys(v),
            C.length, C.name, Object.getPrototypeOf(C) === base];
  } catch (e) { return ['throw', e.name]; }
}
function call(m, name) {
  try { m[name](); return 'returned'; } catch (e) { return e.name; }
}
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  std::ofstream runtime("observe.mjs", std::ios::binary);
  runtime << kRuntime;
  std::vector<string> labels;
  struct Constructor { const char* name; const char* parent; };
  constexpr Constructor constructors[] = {
      {"Base", "Function.prototype"}, {"Implicit", "m.Base"}, {"Spread", "m.Base"},
      {"List", "Array"}, {"Plain", "Function.prototype"}, {"FromPlain", "m.Plain"}};
  for (const auto& [name, parent] : constructors) {
    for (const string args : {"[]", "[1]", "[1,2,3]", "[5]", "['x',null]"}) {
      runtime << "{ const args = " << args << ";\n";
      for (const string reflect : {"false", "true"}) {
        labels.push_back(string(name) + " " + args + " reflect=" + reflect);
        runtime << "{ const run = m => construct(m,'" << name << "',args," << reflect << ","
                << parent << "); rows.push([run(b),run(a)]); }\n";
      }
      runtime << "}\n";
    }
  }
  for (const string name : {"Implicit", "Spread", "List"}) {
    labels.push_back(name + " without new");
    runtime << "rows.push([call(b,'" << name << "'),call(a,'" << name << "')]);\n";
  }
  runtime << "console.log(JSON.stringify(rows, encode));\n";
  runtime.close();
  Require(runtime.good(), "cannot write observation module");
  const auto rows = Json::parse(RunChecked({node.string(), "observe.mjs",
                                           source.string(), emitted.string()}));
  Require(rows.is_array() && rows.size() == labels.size() && rows.size() > 50,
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
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/derived",
                                      {"basic-default.abc", "basic-O0.abc", "basic-O1.abc"}, Compare);
}
