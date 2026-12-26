// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"
#include "node_evidence.h"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <set>
#include <string>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using isa_oracle::FileDigest;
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

fs::path Pinned(const char* variable, const fs::path& fallback) {
  const auto* path = std::getenv(variable);
  if (!path || !*path) return fallback;
  Require(fs::is_regular_file(path), string("missing explicitly pinned tool: ") + path);
  return fs::canonical(path);
}

void CheckFixtures(const isa_oracle::NodeEvidence& tools, const fs::path& root) {
  const fs::path directory = "tests/fixtures/isa/module_entry_try";
  const auto manifest = Json::parse(Read(root / directory / "manifest.json"));
  if (!tools.destination.empty() && fs::is_regular_file(tools.compiler) &&
      fs::is_regular_file(tools.disassembler)) {
    Require(FileDigest(tools.compiler) == manifest.at("compiler_sha256").get<string>(),
            "pinned compiler mismatch");
    Require(FileDigest(tools.disassembler) == manifest.at("disassembler_sha256").get<string>(),
            "pinned disassembler mismatch");
  }

  std::set<fs::path> pending{directory / "entry-O0.abc", directory / "entry-O1.abc"};
  for (const auto& fixture : manifest.at("fixtures")) {
    const fs::path path = fixture.at("path").get<string>();
    Require(pending.erase(path) == 1, "unexpected or duplicate fixture: " + path.string());
    const auto abc = root / path;
    const auto source = root / fixture.at("source").get<string>();
    Require(FileDigest(abc) == fixture.at("sha256").get<string>(), "ABC digest mismatch: " + abc.string());
    Require(FileDigest(source) == fixture.at("source_sha256").get<string>(),
            "source digest mismatch: " + source.string());
    const auto out = fs::absolute(path.stem());
    RunChecked({tools.engine.string(), abc.string(), out.string(), "--value-source", "--debug-artifacts"});
    const auto report = Json::parse(Read(out / "manifest.json"));
    const auto& records = report.at("records");
    Require(records.is_array() && !records.empty(), "no exported record: " + abc.string());
    const auto& record = records.back();
    Require(record.at("source_status") == 0, abc.string() + ": " + record.dump());
    const auto emitted = out / record.at("source").get<string>();
    const auto cases = Compare(tools.node, source, emitted);
    tools.Record(abc, out, source, cases);
  }
  Require(pending.empty(), "missing module entry try fixture");
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 5, "usage: module_entry_try_test engine probe source_root node");
  const auto root = fs::canonical(argv[3]);
  const fs::path sdk = "/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony";
  auto compiler = sdk / "ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc";
  auto disassembler = sdk / "toolchains/ark_disasm";
#ifdef __APPLE__
  if (const auto* path = std::getenv("ABCD_SDK_COMPILER"); path && *path) compiler = fs::absolute(path);
  if (const auto* path = std::getenv("ABCD_SDK_DISASM"); path && *path) disassembler = fs::absolute(path);
#endif
  fs::path evidence;
  if (const auto* path = std::getenv("ABCD_ISA_ORACLE_DIR"); path && *path) evidence = fs::absolute(path);
  const isa_oracle::NodeEvidence tools{
      evidence, fs::canonical(argv[0]), fs::canonical(__FILE__), fs::canonical(argv[1]),
      fs::canonical(argv[2]), fs::canonical(argv[4]), Pinned("ABCD_PINNED_ES2ABC", compiler),
      Pinned("ABCD_PINNED_DISASM", disassembler)};
  cli_fixture::Workspace workspace;
  CheckFixtures(tools, root);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
