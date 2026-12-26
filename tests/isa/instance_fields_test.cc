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
const own = o => Reflect.ownKeys(o).map(k => [k, Object.getOwnPropertyDescriptor(o, k)]);
function observe(m, f) {
  try { return f(m); }
  catch (e) { return ['threw', e.constructor.name, e.message]; }
}
function fields(m, v) {
  const o = new m.A(v);
  return [own(o), o.w, o.m(), m.A.length, m.A.name];
}
function shadow(m) {
  const o = new m.Shadow();
  return [own(o), o.x];
}
function counter(m) {
  const o = new m.Counter();
  return [o.inc(), o.inc(), own(o)];
}
function subclass(m) {
  class Sub extends m.A { constructor() { super(3); this.q = this.x; } }
  return own(new Sub());
}
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  const auto text = cli_fixture::Read(emitted);
  Require(text.find("  x = 7;") != string::npos, "missing   x = 7; in " + emitted.string());
  Require(text.find("callinit") == string::npos, "unexpected callinit in " + emitted.string());
  std::ofstream runtime("observe.mjs", std::ios::binary);
  runtime << kRuntime;
  std::vector<string> labels;
  const auto add = [&](const string& fn, const string& args = "") {
    labels.push_back(fn + "(" + args + ")");
    runtime << "{ const args = [" << args << "]; rows.push([" << fn << "(b, ...args), "
            << "" << fn << "(a, ...args)]); }\n";
  };
  for (const auto* value : {"0", "5", "'q'"}) add("observe", string("m => fields(m, ") + value + ")");
  add("observe", "m => own(new m.Plain())");
  add("observe", "shadow");
  add("observe", "counter");
  add("observe", "subclass");
  add("observe", "m => m.A()");
  runtime << "console.log(JSON.stringify(rows, encode));\n";
  runtime.close();
  Require(runtime.good(), "cannot write observation module");
  const auto rows = Json::parse(RunChecked({node.string(), "observe.mjs",
                                           source.string(), emitted.string()}));
  Require(rows.is_array() && rows.size() == labels.size() && rows.size() >= 8,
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
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/instance_fields",
                                      {"fields-O0.abc", "fields-O1.abc"}, Compare);
}
