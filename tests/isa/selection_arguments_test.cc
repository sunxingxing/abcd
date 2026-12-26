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
  const probe = {get x() { m.log.push('x'); return 7; }};
  const source = value => ({get() { m.log.push('get'); return value; }});
  const results = [
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  // One continuous log captures member lookup, argument evaluation and receiver identity.
  constexpr const char* inputs[] = {
      "m.choose(0)",
      "m.choose('s')",
      "m.either(0, 5)",
      "m.either('a', 5)",
      "m.both(null)",
      "m.both(probe)",
      "m.fallback(null)",
      "m.fallback(undefined)",
      "m.fallback(0)",
      "m.ordered(source(1), null)",
      "m.ordered(source(2), 4)",
      "m.literal({get tag() { m.log.push('tag'); return 't'; }, get delay() { m.log.push('delay'); return 9; }}, null)",
      "m.literal({tag: 'u', delay: 2}, 0)",
  };
  static_assert(std::size(inputs) == 13);
  string runtime = kRuntime;
  for (const string input : inputs) runtime += "  " + input + ",\n";
  runtime += R"js(
  ];
  return {results, log:m.log.slice()};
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
  Require(results.is_array() && results.size() == std::size(inputs) && results.size() >= 13,
          "incomplete input matrix: " + source.string());
  Require(actual == original, emitted.string() + ": expected " + original.dump() +
                              ", observed " + actual.dump());
  return results.size();
}

}  // namespace

int main(int argc, char** argv) {
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/selection_arguments",
                                      {"arguments-default.abc", "arguments-O0.abc", "arguments-O1.abc"}, Compare);
}
