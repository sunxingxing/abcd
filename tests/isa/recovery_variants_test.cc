// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "recovery_variants_runtime.h"

#include "cli_fixture.h"
#include "coverage_matrix.h"
#include "isa/evidence_artifact.h"
#include "node_evidence.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using isa_oracle::FileDigest;
using isa_oracle::Json;
using std::string;
using Strings = std::vector<string>;

// Each input is compiled with default settings, O0, and O1. Count the
// observations separately from the mutation checks, as in the evidence schema.
const std::map<string, size_t> kCases{
    {"bigint", 23}, {"iterator-return", 24}, {"method-accessor", 4},
    {"module-external", 4}, {"module-lazy", 4}, {"module-local", 1},
    {"module-sendable", 4}, {"module-sendable-lazy", 4}, {"module-sendable-local", 1},
    {"property-wide", 4}, {"super-computed", 4}, {"super-named", 4}};

void Write(const fs::path& path, const string& text) {
  std::ofstream stream(path, std::ios::binary);
  stream << text;
  stream.close();
  Require(stream.good(), "cannot write " + path.string());
}

void Mutate(const fs::path& emitted, const string& kind) {
  const auto before = Read(emitted);
  auto after = before;
  if (kind == "bigint") {
    const auto position = after.find("123n");
    if (position != string::npos) after.replace(position, 4, "124n");
  } else {
    for (const string pattern : {"super[", "super.p"}) {
      size_t position = 0;
      while ((position = after.find(pattern, position)) != string::npos) {
        after.replace(position, 5, "this");
        position += 4;
      }
    }
  }
  Require(after != before, "missing mutation site: " + kind);
  Write("mutant.mjs", after);
}

size_t Compare(const fs::path& node, const fs::path& original, const fs::path& emitted) {
  const auto kind = original.stem().string();
  const bool mutate = kind == "bigint" || kind.starts_with("super-");
  const bool live = kind.starts_with("module-") && !kind.ends_with("-local");
  Strings command{node.string(), "--expose-internals", "--experimental-vm-modules",
                  "observe.mjs", original.string(), emitted.string(), kind};
  if (mutate) {
    Mutate(emitted, kind);
    command.push_back("mutant.mjs");
  }
  const auto report = Json::parse(RunChecked(command));
  RunChecked({node.string(), "--check", "adapted.mjs"});
  for (const auto& dependency : report.at("imports"))
    Require(dependency.at(1) == true, "invalid synthetic dependency: " + dependency.dump());
  const auto& pairs = report.at("pairs");
  Require(pairs.is_array() && !pairs.empty() && pairs.size() == kCases.at(kind),
          "missing differential cases: " + kind);
  for (size_t i = 0; i < pairs.size(); ++i) {
    const auto& pair = pairs.at(i);
    if (!pair.is_array() || pair.size() != 2 || pair.at(0) != pair.at(1))
      throw std::runtime_error(kind + " observation " + std::to_string(i) + ": " + pair.dump());
  }
  const auto& control = report.at("control");
  if (mutate || live)
    Require(control.size() == 2 && control.at(0) != control.at(1), "undetected mutation: " + kind);
  else
    Require(control.is_null(), "unexpected control: " + kind);
  return pairs.size();
}

void CheckProbe(const fs::path& probe, const isa_oracle::Catalog& catalog, const fs::path& abc,
                const Json& entry) {
  cli_fixture::RunTo({probe.string(), abc.string()}, "instructions.jsonl");
  std::ifstream rows("instructions.jsonl");
  std::set<unsigned> seen;
  for (string line; std::getline(rows, line);) {
    const auto row = Json::parse(line);
    if (row.at("type") != "instruction") continue;
    const auto opcode = row.at("encoding").at("opcode").get<unsigned>();
    isa_oracle::ValidateEncoding(row, catalog.at(opcode));
    if (row.at("lift").at("status") != "ok")
      throw std::runtime_error("failed lift: " + row.dump());
    seen.insert(opcode);
  }
  Require(rows.eof() && !rows.bad() && !seen.empty(), "incomplete probe");
  Require(Json(seen) == entry.at("opcodes"), "opcode set mismatch: " + Json(seen).dump());
}

Json Recover(const fs::path& engine, const fs::path& abc, const fs::path& out, const Json& entry) {
  RunChecked({engine.string(), abc.string(), out.string(), "--value-source",
              "--language-source", "--debug-artifacts"});
  const auto manifest = Json::parse(Read(out / "manifest.json"));
  Json active;
  for (const auto& row : manifest.at("records")) {
    if (row.at("source_status") == 2) continue;
    Require(active.is_null(), "multiple active records");
    active = row;
  }
  Require(!active.is_null(), "missing active record");
  const auto causes = active.value("source_failure", Json::object())
                          .value("causes", active.value("source_causes", Json::array()));
  const Json actual{{"status", active.at("source_status")}, {"causes", causes}};
  Require(actual == entry.at("recovery"), "unexpected recovery: " + actual.dump());
  if (actual.at("status") != 0)
    Require(!causes.empty() && abc.filename().string().ends_with("-default.abc"),
            "unexplained refusal: " + active.dump());
  return active;
}

void Replay(const isa_oracle::NodeEvidence& tools, const Json& entry, const fs::path& source,
            const fs::path& abc) {
  auto command = entry.at("command").get<Strings>();
  const auto input = fs::path("tests/fixtures/isa/recovery") / source.filename();
  Require(command.size() >= 3 && command.back() == input.generic_string(), "invalid SDK input");
  fs::create_directories(input.parent_path());
  fs::copy_file(source, input, fs::copy_options::overwrite_existing);
  command.front() = tools.compiler.string();
  command.back() = fs::relative(input).generic_string();
  size_t outputs = 0;
  for (auto& arg : command) {
    if (!arg.starts_with("--output=")) continue;
    ++outputs;
    arg = "--output=" + fs::relative(abc).generic_string();
  }
  Require(outputs == 1, "expected one recorded output");
  RunChecked(command);
  Require(FileDigest(abc) == entry.at("sha256").get<string>(), "SDK replay mismatch");
}

fs::path Pinned(const char* name, const char* argument, const fs::path& fallback) {
  const auto* path = argument ? argument : std::getenv(name);
  if (!path || !*path) return fallback;
  Require(fs::is_regular_file(path), string("missing explicitly pinned SDK tool: ") + path);
  return fs::canonical(path);
}

int Run(const isa_oracle::NodeEvidence& tools, const fs::path& fixtures, const fs::path& scan,
        const fs::path& decode, const fs::path& header, bool sdk_only, const fs::path& generate) {
  const bool available = fs::is_regular_file(tools.compiler) && fs::is_regular_file(tools.disassembler);
  if (sdk_only && !available) {
    std::cerr << "Missing SDK tool: pinned es2abc or ark_disasm\n";
    return 77;
  }
  const auto manifest = Json::parse(Read(fixtures / "manifest.json"));
  if (sdk_only || (!tools.destination.empty() && available)) {
    Require(FileDigest(tools.compiler) == manifest.at("compiler_sha256").get<string>(),
            "pinned compiler mismatch");
    Require(FileDigest(tools.disassembler) == manifest.at("disassembler_sha256").get<string>(),
            "pinned disassembler mismatch");
  }
  std::set<string> pending;
  for (const auto& [kind, count] : kCases) {
    Require(count > 0, "empty oracle: " + kind);
    for (const auto* mode : {"default", "o0", "o1"}) pending.insert(kind + "-" + mode + ".abc");
  }
  isa_oracle::Catalog catalog;
  if (!sdk_only) {
    const auto index = fs::absolute("index.json").string();
    RunChecked({scan.string(), index, "isaRecovery", fixtures.string()});
    const auto report = Json::parse(RunChecked({decode.string(), index, "isaRecovery", fixtures.string()}));
    Require(report.at("failed_methods") == 0 && report.at("failed") == 0, report.dump());
    Write("observe.mjs", recovery_variants::kRuntime);
  }
  if (!sdk_only || !generate.empty()) catalog = isa_oracle::ReadCatalog(tools.probe.string(), header);

  // Stage regeneration privately. Publish only a complete byte-identical corpus
  // with its original manifest, never revise the coverage registry here.
  const auto staging = fs::absolute("regenerated");
  if (!generate.empty()) {
    Require(!fs::exists(generate), "expected a new export directory");
    fs::create_directory(staging);
  }
  size_t cases = 0, refusals = 0;
  for (const auto& entry : manifest.at("fixtures")) {
    const auto name = entry.at("path").get<string>();
    try {
      Require(pending.erase(name) == 1, "duplicate or unexpected fixture");
      const auto kind = name.substr(0, name.rfind('-'));
      Require(entry.at("source") == kind + ".js", "source name mismatch");
      const auto source = fixtures / (kind + ".js");
      const auto abc = generate.empty() ? fixtures / name : staging / name;
      Require(FileDigest(source) == entry.at("source_sha256").get<string>(), "source digest mismatch");
      if (generate.empty())
        Require(FileDigest(abc) == entry.at("sha256").get<string>(), "ABC digest mismatch");
      if (sdk_only) {
        Replay(tools, entry, source, generate.empty() ? fs::absolute(name) : abc);
        const auto listing = fs::absolute(name + ".pa");
        RunChecked({tools.disassembler.string(), fs::relative(abc).generic_string(),
                    fs::relative(listing).generic_string()});
      }
      if (sdk_only && generate.empty()) continue;
      CheckProbe(tools.probe, catalog, abc, entry);
      const auto out = fs::absolute("export-" + name);
      const auto record = Recover(tools.engine, abc, out, entry);
      if (!generate.empty()) {
        fs::copy_file(source, staging / source.filename(), fs::copy_options::skip_existing);
        continue;
      }
      if (record.at("source_status") != 0) {
        ++refusals;
        continue;
      }
      const auto executed = Compare(tools.node, source, out / record.at("source").get<string>());
      Strings exclusions;
      if (kind == "module-lazy")
        exclusions.push_back("lazy imports tested with pre-initialized synthetic dependencies");
      tools.Record(abc, out, source, executed, exclusions);
      cases += executed;
    } catch (const std::exception& error) {
      throw std::runtime_error(name + ": " + error.what());
    }
  }
  Require(pending.empty(), "incomplete recovery fixture manifest");
  if (!generate.empty()) {
    fs::copy_file(fixtures / "manifest.json", staging / "manifest.json");
    Require(fs::create_directories(generate), "expected a new export directory");
    for (const auto& file : fs::directory_iterator(staging))
      if (file.path().filename() != "manifest.json") fs::copy_file(file.path(), generate / file.path().filename());
    fs::copy_file(staging / "manifest.json", generate / "manifest.json");
  }
  if (!sdk_only)
    std::cout << manifest.at("fixtures").size() << " recovery fixtures, " << cases
              << " observations, " << refusals << " refusals\n";
  return 0;
}
}  // namespace

int main(int argc, char** argv) try {
  fs::path generate;
  if (argc >= 10 && string(argv[argc - 2]) == "--generate") {
    generate = fs::absolute(argv[argc - 1]);
    argc -= 2;
  }
  const bool sdk_only = !generate.empty() || (argc > 1 && string(argv[argc - 1]) == "--sdk-only");
  if (sdk_only && generate.empty()) --argc;
  Require(argc == 8 || argc == 10,
          "usage: recovery_variants_test engine probe scan decode generated_isa.h fixtures node "
          "[pinned_compiler pinned_disasm] [--sdk-only | --generate new_directory]");
  const auto scan = fs::canonical(argv[3]);
  const auto decode = fs::canonical(argv[4]);
  const auto header = fs::canonical(argv[5]);
  const auto fixtures = fs::canonical(argv[6]);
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
      evidence, fs::canonical(argv[0]), fs::canonical(__FILE__), fs::canonical(argv[1]), fs::canonical(argv[2]),
      fs::canonical(argv[7]), Pinned("ABCD_PINNED_ES2ABC", argc == 10 ? argv[8] : nullptr, compiler),
      Pinned("ABCD_PINNED_DISASM", argc == 10 ? argv[9] : nullptr, disassembler)};
  cli_fixture::Workspace workspace;
  return Run(tools, fixtures, scan, decode, header, sdk_only, generate);
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
