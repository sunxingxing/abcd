// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"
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

struct Scenario {
  const char* name;
  const char* probe;
};
constexpr Scenario kScenarios[] = {
    {"value", "() => 7"},
    {"error", "() => { throw failure; }"},
    {"primitive", "() => { throw 'plain'; }"},
    {"undefinedResult", "() => undefined"},
};

// Keep the runtime adapter in the hashed producer. A unique URL for every
// evaluation prevents even identical input texts from sharing module state.
constexpr char kRuntime[] = R"js(
import {readFileSync} from 'node:fs';
const [original, emitted] = process.argv.slice(1).map(path => readFileSync(path, 'utf8'));
const failure = new Error('probe failed');
let fresh = 0;
function snapshot(value) {
  if (value === failure) return ['failure'];
  if (value instanceof Error) return ['error', value.message];
  if (value === null) return ['null'];
  if (Array.isArray(value)) return ['array', Array.from(value, snapshot)];
  if (typeof value === 'object')
    return ['object', Object.fromEntries(Object.keys(value).map(k => [k,snapshot(value[k])]))];
  if (Object.is(value, -0)) return ['number', '-0'];
  return [typeof value, String(value)];
}
async function observe(text, probe) {
  globalThis.__entryLog = undefined;
  const calls = [];
  globalThis.__entryProbe = key => { calls.push(key); return probe(); };
  const bytes = Buffer.from(text + '\n// ' + (++fresh));
  const ns = await import('data:text/javascript;base64,' + bytes.toString('base64'));
  const exports = Object.keys(ns).sort();
  const values = {ready:ns.ready, late:ns.late, a:ns.get('a'), err:ns.get('err')};
  const counted = [ns.inc(), ns.inc()];
  return {exports, values:snapshot(values), counted:snapshot(counted), calls:snapshot(calls),
          log:globalThis.__entryLog.map(snapshot)};
}
const observations = [];
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  string runtime = kRuntime;
  for (const auto& scenario : kScenarios) {
    runtime += "{ const probe = ";
    runtime += scenario.probe;
    runtime += "; observations.push([await observe(emitted, probe), await observe(original, probe)]); }\n";
  }
  runtime += "console.log(JSON.stringify(observations));\n";
  const auto rows = Json::parse(RunChecked({node.string(), "--input-type=module", "-e", runtime,
                                           source.string(), emitted.string()}));
  Require(rows.is_array() && rows.size() == std::size(kScenarios) && rows.size() >= 4,
          "incomplete observations for " + emitted.string());
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& pair = rows.at(i);
    Require(pair.is_array() && pair.size() == 2 && pair.at(0) == pair.at(1),
            emitted.string() + " " + kScenarios[i].name + ": " + pair.dump());
  }
  return rows.size();
}

}  // namespace

int main(int argc, char** argv) {
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/module_entry_try",
                                      {"entry-O0.abc", "entry-O1.abc"}, Compare);
}
