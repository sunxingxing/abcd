// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"
#include "sdk_roundtrip.h"

#include <exception>
#include <filesystem>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace fs = std::filesystem;
using std::string;
using Strings = std::vector<string>;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using isa_oracle::FileDigest;
using isa_oracle::Json;
using sdk_roundtrip::Adapt;
using sdk_roundtrip::Assembly;
using sdk_roundtrip::Logged;
using sdk_roundtrip::NormalizeNewlines;
using sdk_roundtrip::SdkPath;
using sdk_roundtrip::UnifiedDiff;
using sdk_roundtrip::Unique;
using sdk_roundtrip::Write;

struct Suite {
  fs::path engine, probe, fixtures, root, compiler, disassembler;

  Assembly Disassemble(const fs::path& abc, const fs::path& listing, const fs::path& log) const {
    Logged({disassembler.string(), SdkPath(abc), SdkPath(listing)}, log);
    return Assembly(listing);
  }

  Json Verify(const fs::path& abc, const fs::path& log, bool certificate_only) const {
    Strings command{probe.string(), abc.string()};
    // Only the exporter resolves the module load in completed_self. Its
    // isolated creator probe verifies the raw scope certificate instead.
    if (certificate_only) command.push_back("--certificate-only");
    command.push_back("--current-contract");
    const auto result = cli_fixture::RunCombined(command);
    Write(log, NormalizeNewlines(result.output));
    Require(result.status == 0, abc.string() + ": raw verification failed\n" + result.output);
    return {{"layer", certificate_only ? "raw_scope" : "raw_scope_and_ports"},
            {"status", "pass"}, {"returncode", result.status}};
  }

  void Compare(const string& name, const string& suffix, Json& comparisons) const {
    const auto fixture = name + suffix;
    const auto directory = root / fixture;
    Require(fs::create_directory(directory), directory.string());
    const auto exported = directory / "export";
    const auto input = fixtures / (fixture + ".abc");
    RunChecked({engine.string(), input.string(), exported.string(), "--workers", "8",
                "--value-source", "--language-source", "--debug-artifacts"});
    const auto manifest = Json::parse(Read(exported / "manifest.json"));
    const Json* complete = nullptr;
    for (const auto& record : manifest.at("records")) {
      if (!record.contains("source_status") || record.at("source_status") != 0) continue;
      Require(!complete, "multiple successful records: " + fixture);
      complete = &record;
    }
    Require(complete, "no successful record: " + fixture);
    const auto source = exported / complete->at("source").get<string>();
    Write(directory / "emitted.js", Adapt(source));
    Write(directory / "original.js", Adapt(fixtures / (name + ".js")));

    for (const string mode : {"default", "O0", "O1"}) {
      Json commands = Json::array(), proofs = Json::object();
      auto compile = [&](const string& side) {
        const auto base = mode + "-" + side;
        const auto abc = directory / (base + ".abc");
        commands.push_back(sdk_roundtrip::CompileModule(compiler, directory / (side + ".js"),
                                                        abc, source.stem().string(), mode));
        auto assembly = Disassemble(abc, directory / (base + ".pa"), directory / (base + ".disasm.log"));
        proofs[side] = Verify(abc, directory / (base + ".proof.log"), name == "completed_self");
        return assembly;
      };
      const auto original = compile("original");
      const auto emitted = compile("emitted");
      if (mode == (suffix.empty() ? "O0" : "O1")) {
        // Stage the frozen bytes under the run root even when the fixture
        // directory is on another volume or outside a WSL-mounted drive.
        const auto local = fs::absolute(input.filename());
        fs::copy_file(input, local);
        const auto frozen = Disassemble(local, directory / "fixture-original.pa", directory / "fixture-disasm.log");
        Require(frozen.methods == original.methods, fixture + ": original ABC method comparison failed");
      }

      const auto label = fixture + "/" + mode;
      Require(original.methods.size() == emitted.methods.size(), label + ": method count mismatch");
      Json methods = Json::array();
      for (const auto& method : original.order) {
        Require(emitted.methods.contains(method), label + ": missing " + method);
        methods.push_back({{"method", method}, {"identical", original.methods.at(method) == emitted.methods.at(method)}});
      }
      // Report exact differences, including metadata outside function bodies.
      Write(directory / (mode + ".diff"), UnifiedDiff(original.lines, emitted.lines));
      comparisons.push_back({{"fixture", fixture}, {"mode", mode}, {"identical", original.lines == emitted.lines},
                             {"raw_port_verification", proofs}, {"methods", methods}, {"commands", commands}});
    }
  }

  void Run() const {
    const auto digest = FileDigest(compiler);
    Json comparisons = Json::array();
    for (const string name : {"self", "outer", "branches", "constructor_throw", "completed", "completed_throw",
                              "completed_self", "reentry", "accessors", "member_nested", "member_throwing"}) {
      for (const auto* suffix : {"", "-O1"}) Compare(name, suffix, comparisons);
    }
    const Json report{{"compiler", compiler.string()}, {"sha256", digest}, {"comparisons", comparisons}};
    Write(root / "summary.json", report.dump(2) + "\n");
    size_t identical = 0, passed = 0, unverified = 0;
    for (const auto& row : comparisons) {
      if (row.at("identical") == true) ++identical;
      for (const auto& proof : row.at("raw_port_verification")) {
        if (proof.at("status") == "pass") ++passed;
        else ++unverified;
      }
    }
    std::cout << Json{{"comparisons", comparisons.size()}, {"identical", identical},
                      {"different", comparisons.size() - identical},
                      {"raw_port_verification", {{"pass", passed}, {"unverified", unverified}}},
                      {"sha256", digest}} << '\n';
  }
};

}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 7,
          "usage: class_self_ports_roundtrip_test engine probe fixtures output compiler disassembler");
  for (const auto* tool : {argv[5], argv[6]}) {
    if (!fs::is_regular_file(tool)) {
      std::cerr << "Missing SDK tool: " << tool << '\n';
      return 77;
    }
  }
  const Suite suite{fs::absolute(argv[1]), fs::absolute(argv[2]), fs::canonical(argv[3]),
                    Unique(fs::absolute(argv[4]), "run-"), fs::absolute(argv[5]), fs::absolute(argv[6])};
  fs::current_path(suite.root);
  cli_fixture::Workspace workspace;
  suite.Run();
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
