// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using cli_fixture::Require;
using cli_fixture::Run;
using std::string;
using Command = std::vector<string>;

bool DiagnosticsEnabled(string value) {
  for (char& c : value) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return !value.empty() && value != "0" && value != "OFF" && value != "NO" &&
         value != "FALSE" && value != "N" && value != "IGNORE" && value != "NOTFOUND" &&
         !value.ends_with("-NOTFOUND");
}

string Success(const Command& args, const string& message) {
  const auto result = Run(args);
  Require(result.status == 0, message + ": " + std::to_string(result.status) + ": " + result.output);
  return result.output;
}

Json Rejected(const Command& args, const string& message) {
  const auto result = Run(args);
  Require(result.status != 0, message + ": " + result.output);
  return Json::parse(result.output);
}

void CheckIndex(const Command& index, bool diagnostics) {
  string output;
  for (int pass = 1; pass <= 2; ++pass) {
    output = Success(index, "indexing failed on pass " + std::to_string(pass));
    const auto report = Json::parse(output);
    Require(report.at("files") == 2 && report.at("indexed") == 1 &&
                report.at("static_skipped") == 1 && report.at("records") == 1 &&
                report.at("methods") == 0 && report.at("failed") == 0,
            "wrong index report: " + output);
  }
  if (!diagnostics) {
    for (const auto* field : {"peak_rss_bytes", "memory_baseline_bytes", "address_space_limit_bytes"}) {
      Require(output.find(field) == string::npos, "unexpected index measurements: " + output);
    }
    return;
  }
#ifdef __linux__
  Require(cli_fixture::Available("prlimit"), "prlimit is required for index diagnostics");
  const auto limited = [&](const string& limits, const string& message) {
    Command args{"prlimit", "--as=" + limits};
    args.insert(args.end(), index.begin(), index.end());
    return Success(args, message);
  };
  output = limited("1600000000:1600000000", "default-limit run failed");
  Require(Json::parse(output).at("address_space_limit_bytes") == 1600000000 &&
              output.find("memory_baseline_") == string::npos,
          "inherited limit changed or unexpected baseline: " + output);
  output = limited("134217728:1600000000", "inherited-limit run failed");
  Require(Json::parse(output).at("address_space_limit_bytes") == 134217728,
          "inherited memory limit was raised: " + output);
#else
  const auto report = Json::parse(output);
  const auto& limit = report.at("process_limit");
  Require(limit.at("established") == false && limit.at("kind") == "none" &&
              report.at("address_space_limit_bytes").is_null(),
          "unestablished limit reported as established: " + output);
#endif
}

void CheckManifest(const string& index, const fs::path& root) {
  const auto corpus = root / "corpus";
  const auto manifest = root / "manifest.json";
  const auto stale = root / "stale.json";
  auto contents = Json::parse(cli_fixture::Read(manifest));
  contents.at("entries").at(0).at("detector_revision") = 999;
  std::ofstream file(stale, std::ios::binary);
  file << contents.dump();
  file.close();
  Require(file.good(), "failed to write stale manifest");
  const auto revision = Rejected({index, stale.string(), "fixture", corpus.string()},
                                 "stale detector revision accepted");
  Require(revision.at("results").at(0).at("outcome") == "stale_manifest",
          "wrong stale revision outcome: " + revision.dump());
  Require(Run({index, manifest.string(), "fixture", corpus.string(), "missing", corpus.string()})
                  .status != 0,
          "root absent from manifest silently accepted");

  std::ofstream dynamic(corpus / "dynamic.abc", std::ios::binary | std::ios::app);
  dynamic << "changed";
  dynamic.close();
  Require(dynamic.good(), "failed to append to dynamic.abc");
  const auto changed = Rejected({index, manifest.string(), "fixture", corpus.string()},
                                "changed content accepted using stale manifest");
  Require(changed.at("failed") == 1, "changed content not reported: " + changed.dump());
  Require(changed.at("results").at(0).at("outcome") == "stale_manifest",
          "wrong changed content outcome: " + changed.dump());
  Require(Run({index}).status != 0, "missing arguments accepted");
}

void CheckIntermediateLink(const string& fixture, const string& scan, const string& index,
                           const fs::path& root) {
  const auto nested = root / "nested";
  const auto inner = nested / "inner";
  const auto outside = root / "outside";
  const auto manifest = (root / "nested.json").string();
  Success({fixture, inner.string()}, "nested fixture generation failed");
  Success({scan, manifest, "nested", nested.string()}, "nested fixture classification failed");
  fs::rename(inner, outside);
  fs::create_directory_symlink(outside, inner);
  const auto report = Rejected({index, manifest, "nested", nested.string()},
                               "indexer followed intermediate symlink outside corpus");
  Require(report.at("failed") == 2, "escaped paths were not rejected: " + report.dump());
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 5, "usage: index_cli_test index_fixture abc_scan abc_index resource_diagnostics");
  const auto fixture = fs::absolute(argv[1]).string();
  const auto scan = fs::absolute(argv[2]).string();
  const auto index = fs::absolute(argv[3]).string();
  cli_fixture::Workspace workspace;
  const auto root = fs::current_path();
  const auto corpus = (root / "corpus").string();
  const auto manifest = (root / "manifest.json").string();
  Success({fixture, corpus}, "fixture generation failed");
  Success({scan, manifest, "fixture", corpus}, "fixture classification failed");
  CheckIndex({index, manifest, "fixture", corpus}, DiagnosticsEnabled(argv[4]));
  CheckManifest(index, root);
  CheckIntermediateLink(fixture, scan, index, root);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
