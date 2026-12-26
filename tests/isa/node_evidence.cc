// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "node_evidence.h"

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"
#include "isa/occurrence_writer.h"
#include "oracle_import.h"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <set>
#include <map>
#include <random>
#include <regex>
#include <sstream>
#include <stdexcept>

namespace isa_oracle {
namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::RunChecked;
using cli_fixture::Require;
using std::string;
using Strings = std::vector<string>;

fs::path Unique(const fs::path& directory, const string& prefix) {
  fs::create_directories(directory);
  std::random_device random;
  for (;;) {
    const auto path = directory / (prefix + "-" + std::to_string(random()));
    if (fs::create_directory(path)) return fs::canonical(path);
  }
}

void Write(const fs::path& file, const string& text) {
  std::ofstream output(file, std::ios::binary);
  output << text;
  output.close();
  Require(output.good(), "cannot write " + file.string());
}

bool Logged(const Strings& command, const fs::path& log) {
  const auto result = cli_fixture::RunCombined(command);
  Write(log, result.output);
  return result.status == 0;
}

void ChargeProbe(EventBudget& budget) {
  std::ifstream stream("probe.jsonl");
  Require(stream.good(), "missing probe stream");
  std::map<std::uint64_t, size_t> counts;
  for (string line; std::getline(stream, line);) {
    const auto length = line.size() + !stream.eof();
    if (length > 1024 * 1024) throw std::length_error("probe row resource limit");
    const auto row = Json::parse(line);
    if (row.at("type") != "instruction") continue;
    Require(++counts[row.at("method").get<std::uint64_t>()] <= 65536, "round-trip method event resource limit");
    budget.Admit(4096 + 8 * length);
  }
  Require(stream.eof() && !stream.bad(), "incomplete probe stream");
}

Json Failed(const string& kind, Json details = Json::object()) {
  details["kind"] = kind;
  return {{"events", Json::array()}, {"mismatches", Json::array({details})}};
}

Json RoundTrip(const NodeEvidence& tools, const fs::path& directory, const fs::path& emitted,
               const ProbeEvents& original, bool script) {
  const auto scratch = Unique(fs::current_path(), "round-trip");
  const auto source = scratch / "input.js";
  const auto abc = scratch / "recompiled.abc";
  const auto listing = scratch / "recompiled.pa";
  const auto structure = scratch / "structure";
  // The frame fixtures emit JavaScript. Adapt only simple identifier aliases
  // in standalone named exports. Never rewrite quoted strings in a body.
  static const std::regex alias(R"re( as "([A-Za-z_$][\w$]*)")re");
  static const std::regex declaration(R"re(^\s*export\s*\{\s*[A-Za-z_$][\w$]* as "[A-Za-z_$][\w$]*"\s*,?\s*\}\s*;?\s*$)re");
  std::istringstream input(Read(emitted));
  std::string adapted;
  for (string line; std::getline(input, line);) {
    if (std::regex_match(line, declaration)) line = std::regex_replace(line, alias, " as $1");
    adapted += line;
    if (!input.eof()) adapted += '\n';
  }
  Write(source, adapted);
  Strings command{tools.compiler.string()};
  if (!script) command.push_back("--module");
  command.insert(command.end(), {"--merge-abc", "--opt-level=0", "--extension=js",
                                 "--record-name=isaOracle", "--source-file=input.js",
                                 "--output=" + fs::relative(abc).generic_string(),
                                 fs::relative(source).generic_string()});
  if (!Logged(command, directory / "compile.log")) return Failed("compiler", {{"command", command}});
  if (!Logged({tools.disassembler.string(), fs::relative(abc).generic_string(),
               fs::relative(listing).generic_string()}, directory / "disasm.log")) return Failed("disassembler");
  if (!Logged({tools.engine.string(), abc.string(), structure.string(), "--debug-artifacts"},
              directory / "structure.log")) return Failed("recompiled-metadata");
  EventBudget budget(64 * 1024 * 1024);
  ChargeProbe(budget);
  const auto recompiled = ReadEvents(structure, tools.probe.string(), abc.string());
  ChargeProbe(budget);
  auto result = CompareEvents(original.keys, recompiled.keys, original.rows, recompiled.rows);
  result["compiler"] = DescribeArtifact(tools.compiler);
  result["disassembler"] = DescribeArtifact(tools.disassembler);
  result["command"] = command;
  result["abc"] = CopyArtifact(directory, "round-trip.abc", abc);
  return result;
}
}  // namespace

void NodeEvidence::Record(const fs::path& abc, const fs::path& exported,
                          const fs::path& original, size_t cases, const Strings& exclusions,
                          std::initializer_list<fs::path> dependencies) const {
  if (destination.empty()) return;
  const auto manifest = Json::parse(Read(exported / "manifest.json"));
  const auto digest = FileDigest(abc);
  Require(cases && manifest.at("sha256") == digest && manifest.at("source_contract") == "language_source_v10",
          "oracle identity mismatch: " + abc.string());
  const Json* record = nullptr;
  for (const auto& row : manifest.at("records")) {
    if (row.at("source_status") != 0) continue;
    Require(!record, "multi-record differential needs explicit coverage");
    record = &row;
  }
  Require(record != nullptr, "oracle requires a complete record");
  const auto directory = Unique(destination, producer.stem().string());
  const auto id = record->at("entity").get<std::uint64_t>();
  const auto key = std::to_string(id);
  const auto emitted = exported / record->at("source").get<string>();
  const bool script = record->value("source_language", "") == "javascript-script";
  auto version = cli_fixture::RunChecked({node.string(), "--version"});
  version.erase(version.find_last_not_of(" \r\n\t") + 1);
  Json evidence{{"schema", 1}, {"producer", DescribeArtifact(producer)}, {"writer", DescribeArtifact(writer)},
                {"engine", DescribeArtifact(engine)}, {"probe", DescribeArtifact(probe)},
                {"abc", CopyArtifact(directory, "input.abc", abc)},
                {"original", CopyArtifact(directory, "original.js", original)},
                {"manifest", CopyArtifact(directory, "manifest.json", exported / "manifest.json")},
                {"cases", cases}, {"node_version", version}, {"contract", manifest.at("source_contract")},
                {"exclusions", exclusions}, {"dependencies", Json::array()}};
  for (const auto& dependency : dependencies)
    evidence["dependencies"].push_back(DescribeArtifact(dependency));
  const auto copy = CopyArtifact(directory, key + (script ? ".js" : ".mjs"), emitted);
  const auto subdir = directory / key;
  fs::create_directory(subdir);
  const auto events = ReadEvents(exported, probe.string(), abc.string());
  Json trip;
  try {
    trip = fs::is_regular_file(compiler) && fs::is_regular_file(disassembler)
               ? RoundTrip(*this, subdir, emitted, events, script)
               : Failed("missing-pinned-sdk");
  } catch (const std::length_error& error) {
    trip = Failed("resource", {{"reason", error.what()}});
  }
  Json receipt = nullptr;
  if (trip.contains("abc")) {
    const auto path = directory / (key + "-round-trip.json");
    Write(path, trip.dump(2) + "\n");
    receipt = DescribeArtifact(path);
  }
  evidence["records"] = Json::array({Json{{"record", id}, {"source_mode", script ? "script" : "module"},
      {"emitted", copy}, {"round_trip", receipt}, {"round_trip_mismatches", trip.at("mismatches")}}});
  const auto occurrences = directory / "occurrences.jsonl.gz";
  WriteOccurrences(occurrences, digest, events.rows, Json{{key, trip}});
  evidence["occurrences"] = DescribeArtifact(occurrences);
  Write(directory / "evidence.tmp", evidence.dump(2) + "\n");
  fs::rename(directory / "evidence.tmp", directory / "evidence.json");
}
namespace {
fs::path Pinned(const char* variable, const fs::path& fallback) {
  const auto* path = std::getenv(variable);
  if (!path || !*path) return fallback;
  Require(fs::is_regular_file(path), string("missing explicitly pinned tool: ") + path);
  return fs::canonical(path);
}

void CheckFixtures(const NodeEvidence& tools, const fs::path& root, const fs::path& directory,
                   std::initializer_list<const char*> files, CompareModule compare) {
  const auto manifest = Json::parse(Read(root / directory / "manifest.json"));
  if (!tools.destination.empty() && fs::is_regular_file(tools.compiler) &&
      fs::is_regular_file(tools.disassembler)) {
    Require(FileDigest(tools.compiler) == manifest.at("compiler_sha256").get<string>(),
            "pinned compiler mismatch");
    Require(FileDigest(tools.disassembler) == manifest.at("disassembler_sha256").get<string>(),
            "pinned disassembler mismatch");
  }

  std::set<fs::path> pending;
  for (auto file : files) pending.insert(directory / file);
  for (const auto& fixture : manifest.at("fixtures")) {
    const fs::path path = fixture.at("path").get<string>();
    Require(pending.erase(path) == 1, "unexpected or duplicate fixture: " + path.string());
    const auto abc = root / path;
    const auto source = root / fixture.at("source").get<string>();
    Require(FileDigest(abc) == fixture.at("sha256").get<string>(), "ABC digest mismatch: " + abc.string());
    Require(FileDigest(source) == fixture.at("source_sha256").get<string>(),
            "source digest mismatch: " + source.string());
    const auto out = fs::absolute(path.stem());
    RunChecked({tools.engine.string(), abc.string(), out.string(), "--workers", "8",
                "--value-source", "--debug-artifacts"});
    const auto report = Json::parse(Read(out / "manifest.json"));
    const auto& records = report.at("records");
    Require(records.is_array() && !records.empty(), "no exported record: " + abc.string());
    const auto& record = records.back();
    Require(record.at("source_status") == 0, abc.string() + ": " + record.dump());
    const auto emitted = out / record.at("source").get<string>();
    const auto cases = compare(tools.node, source, emitted);
    tools.Record(abc, out, source, cases);
  }
  Require(pending.empty(), "missing frozen module in manifest");
}
}  // namespace

int RunFrozenModules(int argc, char** argv, const fs::path& producer, const fs::path& directory,
                     std::initializer_list<const char*> files, CompareModule compare) try {
  Require(argc == 5, "usage: frozen module test: engine probe source_root node");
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
      evidence, fs::canonical(argv[0]), fs::canonical(producer), fs::canonical(argv[1]),
      fs::canonical(argv[2]), fs::canonical(argv[4]), Pinned("ABCD_PINNED_ES2ABC", compiler),
      Pinned("ABCD_PINNED_DISASM", disassembler)};
  cli_fixture::Workspace workspace;
  CheckFixtures(tools, root, directory, files, compare);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
}  // namespace isa_oracle
