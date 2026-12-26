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

struct Scenario {
  const char* name;
  const char* probe;
};
constexpr Scenario kScenarios[] = {
    {"value", "tag => 'ok:' + tag"},
    {"error", "() => { throw failure; }"},
    {"primitive", "() => { throw 'plain'; }"},
};

// Fresh module URLs force static initialization on every observation. Tag
// undefined explicitly so JSON preserves the value of the uninitialized z
// field independently of the membership and own-property checks.
constexpr char kRuntime[] = R"js(
import {readFileSync} from 'node:fs';
const [original, emitted] = process.argv.slice(1).map(path => readFileSync(path, 'utf8'));
const failure = new Error('probe failed');
let fresh = 0;
function snapshot(value) {
  if (value === failure) return ['failure'];
  if (value === null) return ['null'];
  if (Array.isArray(value)) return ['array', value.map(snapshot)];
  if (value instanceof Error) return ['error', value.name, value.message];
  if (typeof value === 'object')
    return ['object', Object.fromEntries(Object.keys(value).map(key => [key, snapshot(value[key])]))];
  if (Object.is(value, -0)) return ['number', '-0'];
  return [typeof value, String(value)];
}
async function observe(text, probe) {
  const log = [];
  globalThis.__log = log;
  globalThis.__seed = tag => { log.push(['seed', tag]); return 'seed:' + tag; };
  globalThis.__probe = tag => { log.push(['probe', tag]); return probe(tag); };
  const bytes = Buffer.from(text + '\n// ' + (++fresh));
  const ns = await import('data:text/javascript;base64,' + bytes.toString('base64'));
  const statics = {x: ns.A.x, y: ns.A.y, m: new ns.A().m(),
                   own: Object.getOwnPropertyNames(ns.A).sort()};
  const other = {list: ns.B.list, z: 'z' in ns.B, zv: ns.B.z, get: new ns.B().get(),
                 own: Object.getOwnPropertyNames(ns.B).sort()};
  return {statics: snapshot(statics), other: snapshot(other), log: snapshot(log)};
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
  Require(rows.is_array() && rows.size() == std::size(kScenarios) && rows.size() >= 3,
          "incomplete static field observations: " + emitted.string());
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& pair = rows.at(i);
    const auto context = emitted.string() + " " + kScenarios[i].name;
    Require(pair.is_array() && pair.size() == 2, context);
    for (const auto* key : {"statics", "other", "log"}) {
      const auto& actual = pair.at(0).at(key);
      const auto& expected = pair.at(1).at(key);
      Require(actual == expected, context + " " + key + ": expected " + expected.dump() +
                                  ", observed " + actual.dump());
    }
  }
  return rows.size();
}
}  // namespace

int main(int argc, char** argv) {
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/phased_static_fields",
                                      {"fields-default.abc", "fields-O0.abc", "fields-O1.abc"}, Compare);
}
