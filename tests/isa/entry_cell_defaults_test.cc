// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/event_correspondence.h"
#include "node_evidence.h"

#include <filesystem>
#include <iterator>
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
  if (typeof value === 'function' || typeof value === 'symbol') return {type:typeof value};
  if (value === undefined) return {type:'undefined'};
  if (typeof value === 'number' && !Number.isFinite(value)) return {type:'number', value:String(value)};
  if (Object.is(value, -0)) return {type:'number', value:'-0'};
  return value;
}
async function observe(path, id) {
  const m = await load(path, id);
  const v = new m.View(1, {}), w = new m.View(undefined, {}, 0, 7);
  const results = [
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  // Keep the two constructions ahead of all reads and preserve member-call receivers.
  constexpr const char* inputs[] = {
      "[v.show(), v.local, v.id]",
      "[w.show(), w.local, w.id]",
      "[m.View.length, m.Made.length, m.sum.length, m.self.length]",
      "[new m.Made(1).constructor === m.Made, m.Made(1), m.Made(1, undefined), m.Made(1, null)]",
      "[m.sum(1), m.sum(1, 4), m.sum('a', undefined)]",
      "[m.self(1), m.self(1, 2)]",
      "[m.many.length, m.many(1), m.many(1, 0, null, 0), m.many(1, undefined, 5)]",
  };
  static_assert(std::size(inputs) == 7);
  string runtime = kRuntime;
  for (const string input : inputs) runtime += "  " + input + ",\n";
  runtime += R"js(
  ];
  return {results};
}
const original = await observe(process.argv[1], 1);
const emitted = await observe(process.argv[2], 2);
console.log(JSON.stringify([original, emitted], encode));
)js";
  const auto pair = Json::parse(RunChecked({node.string(), "--input-type=module", "-e", runtime,
                                           source.string(), emitted.string()}));
  Require(pair.is_array() && pair.size() == 2, "missing differential observations");
  const auto& original = pair.at(0);
  const auto& actual = pair.at(1);
  const auto& results = original.at("results");
  Require(results.is_array() && results.size() == std::size(inputs) && results.size() >= 7,
          "incomplete input matrix: " + source.string());
  Require(actual == original, emitted.string() + ": expected " + original.dump() +
                              ", observed " + actual.dump());
  return results.size();
}

}  // namespace

int main(int argc, char** argv) {
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/entry_cell_defaults",
                                      {"defaults-default.abc", "defaults-O0.abc", "defaults-O1.abc"}, Compare);
}
