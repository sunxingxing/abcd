// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "verified_variants_abc.h"
#include "verified_variants_runtime.h"

#include "cli_fixture.h"
#include "coverage_matrix.h"
#include "isa/evidence_artifact.h"
#include "node_evidence.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <regex>
#include <sstream>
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

using verified_variants::EntryModule;
using verified_variants::MakeIndexed;

void Write(const fs::path& path, const string& text) {
  std::ofstream stream(path, std::ios::binary);
  stream << text;
  stream.close();
  Require(stream.good(), "cannot write " + path.string());
}

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted, const string& kind) {
  static const std::map<string, size_t> counts{
      {"constructed", 4}, {"expressions", 106}, {"wide-new", 2}, {"wide-super", 1}};
  RunChecked({node.string(), "--check", emitted.string()});
  Write("observe.mjs", verified_variants::Runtime(kind));
  const auto observe = [&](const fs::path& path, const string& side) {
    auto report = Json::parse(RunChecked({node.string(), "observe.mjs", path.string(), side}));
    const auto& rows = report.at("observations");
    Require(rows.is_array() && rows.size() == counts.at(kind), side + " observation count");
    return report;
  };
  const auto actual = observe(emitted, "emitted");
  const auto expected = observe(source, "original");
  const auto& rows = actual.at("observations");
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& reference = expected.at("observations").at(i);
    if (rows.at(i) != reference)
      throw std::runtime_error("case " + std::to_string(i) + ": " + rows.at(i).dump() +
                               " expected " + reference.dump());
  }
  if (kind == "wide-super") {
    Require(actual.at("length") == 270 && actual.at("arrayBase") == true, "wrong WideArray layout");
  } else if (kind == "constructed") {
    const auto before = Read(emitted);
    const auto changed = std::regex_replace(before, std::regex(R"(\[[0-9]+\])"), "[7]",
                                            std::regex_constants::format_first_only);
    Require(before != changed, "index mutation must change printed program");
    Write("mutant.mjs", changed);
    const auto mutant = observe("mutant.mjs", "mutant");
    Require(mutant.at("observations").at(0) != expected.at("observations").at(0),
            "wrong index must be observed");
  }
  return rows.size();
}

size_t Recover(const isa_oracle::NodeEvidence& tools, const fs::path& abc,
               const fs::path& source, const string& kind) {
  const auto out = fs::absolute("export-" + abc.stem().string());
  RunChecked({tools.engine.string(), abc.string(), out.string(), "--value-source",
              "--language-source", "--debug-artifacts"});
  const auto manifest = Json::parse(Read(out / "manifest.json"));
  Json active;
  for (const auto& row : manifest.at("records")) {
    if (row.at("source_status") == 2) continue;
    Require(active.is_null(), "multiple active records");
    active = row;
  }
  Require(!active.is_null() && active.at("source_status") == 0, "incomplete recovery: " + active.dump());
  const auto cases = Compare(tools.node, source, out / active.at("source").get<string>(), kind);
  tools.Record(abc, out, source, cases);
  return cases;
}

void CheckScale(const isa_oracle::Catalog& catalog, const native_frame::Encoder& encoder,
                const fs::path& probe) {
  const string variant = "WIDE_LDOBJBYINDEX_PREF_IMM32";
  const auto opcode = encoder.Opcode(variant);
  for (size_t count : {200, 201, 400, 800}) {
    const auto specimen = MakeIndexed(encoder, catalog, variant, count);
    const auto build = [&](size_t limit) { return EntryModule::Build(specimen.code, "DYNAMIC1206", limit); };
    size_t low = 0, high = 1024 * 1024;
    const auto expected = build(high);
    while (low < high) {
      const auto mid = (low + high) / 2;
      try {
        build(mid);
        high = mid;
      } catch (const std::length_error&) {
        low = mid + 1;
      }
    }
    Require(low > 0 && build(low) == expected, "builder boundary changed output");
    try {
      build(low - 1);
      throw std::runtime_error("builder accepted one byte below minimum");
    } catch (const std::length_error&) {
    }
    Write("scale.abc", expected);
    std::istringstream rows(RunChecked({probe.string(), fs::absolute("scale.abc").string()}));
    size_t hits = 0;
    for (string line; std::getline(rows, line);) {
      const auto row = Json::parse(line);
      if (row.at("type") != "instruction" || row.at("encoding").at("opcode") != opcode) continue;
      isa_oracle::ValidateEncoding(row, catalog.at(opcode));
      Require(row.at("lift").at("status") == "ok", row.dump());
      ++hits;
    }
    Require(hits == count, "unexpected wide index count " + std::to_string(hits));
  }
}

void Replay(const isa_oracle::NodeEvidence& tools, const Json& entry, const fs::path& source,
            const fs::path& abc) {
  auto command = entry.at("command").get<Strings>();
  const auto input = fs::path("tests/fixtures/isa/verified") / source.filename();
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
  const auto catalog = isa_oracle::ReadCatalog(tools.probe.string(), header);
  const native_frame::Encoder encoder(catalog);
  if (!sdk_only) {
    const auto index = fs::absolute("index.json").string();
    RunChecked({scan.string(), index, "verified", fixtures.string()});
    const auto report = Json::parse(RunChecked({decode.string(), index, "verified", fixtures.string()}));
    Require(report.at("failed_methods") == 0 && report.at("failed") == 0, "corpus decode failure");
    for (const auto& row : report.at("results")) Require(row.at("outcome") == "decoded", row.dump());
    CheckScale(catalog, encoder, tools.probe);
  }

  std::set<string> pending;
  for (const string kind : {"expressions", "wide-new", "wide-super"})
    for (const string mode : {"default", "o0", "o1"}) pending.insert(kind + "-" + mode + ".abc");
  std::set<std::pair<string, string>> indexed;
  for (const string variant : {"LDOBJBYINDEX_IMM8_IMM16", "LDOBJBYINDEX_IMM16_IMM16",
                               "WIDE_LDOBJBYINDEX_PREF_IMM32", "DEPRECATED_LDOBJBYINDEX_PREF_V8_IMM32",
                               "STOBJBYINDEX_IMM8_V8_IMM16", "STOBJBYINDEX_IMM16_V8_IMM16",
                               "WIDE_STOBJBYINDEX_PREF_V8_IMM32"})
    for (const string profile : {"DYNAMIC1206", "DYNAMIC2400"}) indexed.emplace(variant, profile);

  const auto staging = fs::absolute("regenerated");
  if (!generate.empty()) {
    Require(!fs::exists(generate), "expected a new export directory");
    fs::create_directory(staging);
  }
  size_t cases = 0;
  for (const auto& entry : manifest.at("fixtures")) {
    const auto name = entry.at("path").get<string>();
    try {
      const bool constructed = entry.at("origin") == "constructed";
      const auto kind = constructed ? string("constructed") : name.substr(0, name.rfind('-'));
      const auto abc = (generate.empty() ? fixtures : staging) / name;
      const auto source = (constructed ? abc.stem().string() : kind) + ".js";
      Require(entry.at("source") == source, "incorrect source name");
      if (constructed) {
        const auto variant = entry.at("variant").get<string>();
        const auto profile = entry.at("profile").get<string>();
        Require(indexed.erase({variant, profile}) == 1, "unexpected or duplicate index variant");
        auto stem = variant + "-" + profile;
        for (auto& ch : stem)
          if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        Require(name == stem + ".abc", "incorrect constructed filename");
        Require(entry.at("opcodes") == Json::array({encoder.Opcode(variant)}), "wrong indexed opcode");
        const auto specimen = MakeIndexed(encoder, catalog, variant);
        const auto bytes = EntryModule::Build(specimen.code, profile);
        if (!generate.empty()) {
          Write(abc, bytes);
          Write(staging / source, specimen.source);
        } else {
          Require(Read(abc) == bytes, "constructed ABC mismatch");
          Require(Read(fixtures / source) == specimen.source, "constructed source mismatch");
        }
      } else {
        Require(entry.at("origin") == "es2abc" && pending.erase(name) == 1, "unexpected SDK fixture");
        Require(FileDigest(fixtures / source) == entry.at("source_sha256").get<string>(), "SDK source digest");
        if (sdk_only) Replay(tools, entry, fixtures / source, generate.empty() ? fs::absolute(name) : abc);
        if (!generate.empty())
          fs::copy_file(fixtures / source, staging / source, fs::copy_options::skip_existing);
      }
      const auto original = abc.parent_path() / source;
      Require(FileDigest(abc) == entry.at("sha256").get<string>(), "ABC digest mismatch");
      Require(FileDigest(original) == entry.at("source_sha256").get<string>(), "source digest mismatch");
      if (sdk_only) {
        const auto listing = fs::absolute(name + ".pa");
        RunChecked({tools.disassembler.string(), fs::relative(abc).generic_string(),
                    fs::relative(listing).generic_string()});
      } else {
        cases += Recover(tools, abc, original, kind);
      }
    } catch (const std::exception& error) {
      throw std::runtime_error(name + ": " + error.what());
    }
  }
  Require(pending.empty() && indexed.empty(), "incomplete verified fixture manifest");
  if (!generate.empty()) {
    Require(fs::create_directories(generate), "expected a new export directory");
    for (const auto& file : fs::directory_iterator(staging))
      fs::copy_file(file.path(), generate / file.path().filename());
    fs::copy_file(fixtures / "manifest.json", generate / "manifest.json");
  }
  if (!sdk_only)
    std::cout << manifest.at("fixtures").size() << " verified fixtures, " << cases << " observations\n";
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
          "usage: verified_variants_test engine probe scan decode generated_isa.h fixtures node "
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
