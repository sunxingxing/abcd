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
function describe(object, key) {
  const d = Object.getOwnPropertyDescriptor(object, key);
  return [typeof d.get, typeof d.set, d.enumerable, d.configurable];
}
async function observe(path, id) {
  globalThis.__probe = () => { throw new Error('probe'); };
  const ns = await load(path, id);
  const a = new ns.A();
  const result = {};
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  // Retain the original evaluation order and keep all calls on one module instance.
  constexpr const char* observations[] = {
      "before = a.v; a.v = 5; ns.A.s = 9",
      "after = a.v",
      "s = ns.A.s",
      "log = globalThis.__log",
      "proto = describe(ns.A.prototype, 'v')",
      "stat = describe(ns.A, 's')",
      "mk = ns.mk(1)",
  };
  string runtime = kRuntime;
  for (const string expression : observations)
    runtime += "result." + expression + ";\n";
  runtime += R"js(
  return result;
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
  Require(original.is_object() && original.size() == std::size(observations),
          "incomplete observations: " + source.string());
  Require(actual == original, emitted.string() + ": expected " + original.dump() +
                              ", observed " + actual.dump());
  // Preserve the six-case receipt while comparing the setter log as well.
  const auto cases = original.size() - 1;
  Require(cases >= 4, "insufficient observations");
  return cases;
}

}  // namespace

int main(int argc, char** argv) {
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/phased_accessors",
                                      {"accessors-default.abc", "accessors-O0.abc", "accessors-O1.abc"}, Compare);
}
