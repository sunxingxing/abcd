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
async function observe(path, id, argument) {
  const ns = await load(path, id);
  const made = ns.make();
  const passed = ns.pass();
  return {made:[made.constructor === ns.X, made.a, made.b],
          call:ns.call(argument),
          pass:[passed[0] === ns.X, passed[1] === ns.helper]};
}
const argument = Number(process.argv[3]);
const original = await observe(process.argv[1], 1, argument);
const emitted = await observe(process.argv[2], 2, argument);
console.log(JSON.stringify([original, emitted], encode));
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  const auto pair = Json::parse(RunChecked({node.string(), "--input-type=module", "-e", kRuntime,
                                           source.string(), emitted.string(), "3"}));
  size_t cases = 0;
  for (const string observation : {"made", "call", "pass"}) {
    const auto& expected = pair.at(0).at(observation);
    const auto& actual = pair.at(1).at(observation);
    Require(actual == expected, emitted.string() + " " + observation + ": expected " +
                                expected.dump() + ", observed " + actual.dump());
    ++cases;
  }
  Require(cases >= 3, "incomplete copied module read observations");
  return cases;
}

}  // namespace

int main(int argc, char** argv) {
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/module_guard_copies",
                                      {"copies-default.abc", "copies-O0.abc", "copies-O1.abc"}, Compare);
}
