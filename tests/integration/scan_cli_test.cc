// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <string>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::Run;
using std::string;

void CheckScan(const string& scan, bool diagnostics) {
  const auto root = fs::current_path();
  const auto corpus = root / "corpus";
  fs::create_directory(corpus);
  std::ofstream file(corpus / "bad.abc", std::ios::binary);
  file << "bad";
  file.close();
  Require(file.good(), "failed to write bad.abc");

  for (int pass = 1; pass <= 2; ++pass) {
    const auto result = Run({scan, (root / "index.json").string(), "fixture", corpus.string()});
    const auto& output = result.output;
    Require(result.status == 0, "scan failed: " + std::to_string(result.status) + ": " + output);
    const auto report = nlohmann::json::parse(output);
    if (diagnostics) {
      const auto& rss = report.at("peak_rss_bytes");
      Require(rss.is_number() && rss >= 0 && output.find("memory_baseline_") == string::npos,
              "wrong scan measurements: " + output);
    } else {
      Require(output.find("peak_rss_bytes") == string::npos &&
                  output.find("memory_baseline_bytes") == string::npos,
              "unexpected scan measurements: " + output);
    }
    Require(report.at("files") == 1 && report.at("invalid") == 1, "wrong scan report: " + output);
    if (pass == 1) {
      Require(report.at("classified") == 1 && report.at("reused") == 0,
              "first scan did not classify: " + output);
    } else {
      Require(report.at("classified") == 0 && report.at("reused") == 1,
              "second scan did not reuse: " + output);
    }
  }
  Require(Run({scan}).status != 0, "missing arguments accepted");
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: scan_cli_test abc_scan 1|0");
  const auto scan = fs::absolute(argv[1]).string();
  const string flag = argv[2];
  Require(flag == "1" || flag == "0", "invalid diagnostics flag: " + flag);
  cli_fixture::Workspace workspace;
  CheckScan(scan, flag == "1");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
