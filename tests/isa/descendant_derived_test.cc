// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/event_correspondence.h"
#include "node_evidence.h"

#include <filesystem>
#include <string>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using isa_oracle::Json;
using std::string;

// Distinct URLs force a fresh evaluation even for identical source text.
// Preserve JS values that JSON would otherwise omit or convert to null.
constexpr char kRuntime[] = R"js(
import {readFileSync} from 'node:fs';
async function load(path, id) {
  const bytes = Buffer.from(readFileSync(path, 'utf8') + '\n// ' + id);
  return import('data:text/javascript;base64,' + bytes.toString('base64'));
}
function encode(key, value) {
  if (value === undefined) return {type:'undefined'};
  if (typeof value === 'number' && !Number.isFinite(value)) return {type:'number', value:String(value)};
  if (Object.is(value, -0)) return {type:'number', value:'-0'};
  return value;
}
function shape(object) {
  const own = Object.keys(object).map(key => [key, object[key]]);
  const chain = [];
  for (let p = Object.getPrototypeOf(object); p; p = Object.getPrototypeOf(p))
    chain.push(p.constructor.name);
  return {own, chain, m:typeof object.m === 'function' ? object.m() : null};
}
function run(create) {
  try { return shape(create()); }
  catch (error) { return ['threw', error.message]; }
}
async function observe(path, id) {
  globalThis.__probe = () => { throw new Error('probe'); };
  const ns = await load(path, id);
  const results = [];
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  string runtime = kRuntime;
  Json calls = Json::array();
  for (const string input : {"1", "'boom'", "0"}) {
    for (const string creator : {"new ns.D", "ns.make", "ns.nested"}) {
      const auto call = creator + "(" + input + ")";
      calls.push_back(call);
      runtime += "results.push(run(() => " + call + "));\n";
    }
  }
  runtime += R"js(
  return {results, log:String(globalThis.__log)};
}
const original = await observe(process.argv[1], 1);
const emitted = await observe(process.argv[2], 2);
console.log(JSON.stringify([original, emitted], encode));
)js";
  const auto pair = Json::parse(RunChecked({node.string(), "--input-type=module", "-e", runtime,
                                           source.string(), emitted.string()}));
  const auto& expected = pair.at(0).at("results");
  const auto& actual = pair.at(1).at("results");
  Require(expected.is_array() && actual.is_array() && expected.size() == calls.size() &&
          actual.size() == calls.size() && expected.size() >= 4, "incomplete derived class matrix");
  for (size_t i = 0; i < calls.size(); ++i)
    Require(expected.at(i) == actual.at(i), emitted.string() + " " + calls.at(i).get<string>() +
            ": expected " + expected.at(i).dump() + ", observed " + actual.at(i).dump());
  Require(pair.at(0).at("log") == pair.at(1).at("log"), emitted.string() + ": module log differs");
  return expected.size();
}

}  // namespace

int main(int argc, char** argv) {
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/descendant_derived",
                                      {"derived-default.abc", "derived-O0.abc", "derived-O1.abc",
                                       "entry-default.abc", "entry-O0.abc", "entry-O1.abc",
                                       "captured-default.abc", "captured-O0.abc", "captured-O1.abc"}, Compare);
}
