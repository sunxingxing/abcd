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
async function observe(path, id) {
  const ns = await load(path, id);
  const log = globalThis.__log.slice();
  const after = [];
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  // Capture initialization (including the early temporal-dead-zone failure)
  // before observing the live binding and subsequent counter updates.
  string runtime = kRuntime;
  for (const string operation : {"ns.setX(9)", "ns.x", "ns.bump(3)", "ns.bump(-1)"})
    runtime += "after.push(" + operation + ");\n";
  runtime += R"js(
  return {log, after, x:ns.x};
}
const original = await observe(process.argv[1], 1);
const emitted = await observe(process.argv[2], 2);
console.log(JSON.stringify([original, emitted], encode));
)js";
  const auto pair = Json::parse(RunChecked({node.string(), "--input-type=module", "-e", runtime,
                                           source.string(), emitted.string()}));
  const auto& expected = pair.at(0);
  const auto& actual = pair.at(1);
  Require(expected.at("log").is_array() && expected.at("after").is_array() &&
          expected.at("after").size() == 4, "incomplete module write observations");
  Require(actual == expected, emitted.string() + ": expected " + expected.dump() +
                              ", observed " + actual.dump());
  const auto cases = expected.at("log").size() + expected.at("after").size();
  Require(cases >= 4, "insufficient module write observations");
  return cases;
}

}  // namespace

int main(int argc, char** argv) {
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/guarded_module_writes",
                                      {"writes-default.abc", "writes-O0.abc", "writes-O1.abc"}, Compare);
}
