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
  if (value === undefined) return {type:'undefined'};
  if (typeof value === 'number' && !Number.isFinite(value)) return {type:'number', value:String(value)};
  if (Object.is(value, -0)) return {type:'number', value:'-0'};
  return value;
}
const settle = run => Promise.resolve().then(run).then(
  value => ['ok', value], error => ['error', error.constructor.name]);
async function observe(path, id) {
  const m = await load(path, id);
  const calls = [];
  const counted = value => () => { calls.push(value); return value; };
  const results = [];
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  constexpr const char* inputs[] = {
      "m.pick({p: 1})",
      "m.pick({p: 0})",
      "m.fallback(null)",
      "m.fallback(0)",
      "m.either(counted(0), 'y')",
      "m.either(counted('z'), 'y')",
      "m.guarded(() => { throw new Error('t'); }, 0, 'u')",
      "m.guarded(() => 1, 'v', 'u')",
      "m.plain(undefined)",
      "m.plain(false)",
      "m.joined('', 3)",
      "m.joined('a', 3)",
      "m.passed(async v => calls.push(v), null)",
      "m.passed(async v => calls.push(v), 'q')",
  };
  // Schedule each call in a microtask, including synchronous throws. Await
  // settlement before the next call so all observations share the same log.
  string runtime = kRuntime;
  for (const string input : inputs)
    runtime += "results.push(await settle(() => " + input + "));\n";
  runtime += R"js(
  return {results, calls, log:m.log.slice()};
}
const original = await observe(process.argv[1], 1);
const emitted = await observe(process.argv[2], 2);
console.log(JSON.stringify([original, emitted], encode));
)js";
  const auto pair = Json::parse(RunChecked({node.string(), "--input-type=module", "-e", runtime,
                                           source.string(), emitted.string()}));
  Require(pair.is_array() && pair.size() == 2, "missing differential observations");
  const auto& expected = pair.at(0);
  const auto& actual = pair.at(1);
  const auto& results = expected.at("results");
  Require(results.is_array() && results.size() == std::size(inputs) && results.size() >= 14,
          "incomplete input matrix: " + source.string());
  Require(actual == expected, emitted.string() + ": expected " + expected.dump() +
                              ", observed " + actual.dump());
  return results.size();
}

}  // namespace

int main(int argc, char** argv) {
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/phased_selections",
                                      {"selections-default.abc", "selections-O0.abc", "selections-O1.abc"}, Compare);
}
