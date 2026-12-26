// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <filesystem>
#include <iostream>
#include <nlohmann/json.hpp>
#include <string>

namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using cli_fixture::Require;
using cli_fixture::Run;
using std::string;

enum class ExpectedStatus { Success, One, Nonzero };

struct Analysis {
  string stage;
  string fixture;
  string scan;
  string inspect;

  Json Report(const string& mode, ExpectedStatus expected = ExpectedStatus::Success) const {
    const auto root = fs::current_path();
    const bool separate = stage == "references";
    const auto corpus = (root / (separate ? mode : stage)).string();
    const auto manifest = (separate ? root / (mode + ".json") : root / stage / "index.json").string();
    const auto context = stage + " --" + mode;
    const auto created = Run({fixture, corpus, "--" + mode});
    Require(created.status == 0, context + ": fixture failed: " + created.output);
    const auto scanned = Run({scan, manifest, "fixture", corpus});
    Require(scanned.status == 0, context + ": scan failed: " + scanned.output);
    const auto result = Run({inspect, manifest, "fixture", corpus});
    const bool matches = expected == ExpectedStatus::Nonzero
                             ? result.status != 0
                             : result.status == (expected == ExpectedStatus::One ? 1 : 0);
    Require(matches, context + ": unexpected status " + std::to_string(result.status) +
                         ": " + result.output);
    return Json::parse(result.output);
  }
};

void CheckEnvironments(const Analysis& analysis) {
  for (const string mode : {"environment-method", "source-loop", "environment-conflict",
                            "source-exception", "invalid-method"}) {
    const bool invalid = mode == "invalid-method";
    const auto report = analysis.Report(mode, invalid ? ExpectedStatus::One : ExpectedStatus::Success);
    const bool rejected = mode == "environment-conflict" || mode == "source-exception";
    const auto* count = invalid ? "failed_methods" :
                        rejected ? "environment_rejected" : "environment_methods";
    Require(report.at(count) == 1, mode + ": incorrect " + count + ": " + report.dump());
    Require(report.at("static_skipped") == 1, mode + ": static exclusion lost: " + report.dump());
    if (rejected) {
      Require(report.at("environment_obstacles").at(0).at("category") == "flow",
              mode + ": missing structural obstacle: " + report.dump());
    }
    if (mode == "environment-method") {
      Require(report.at("environment_allocations") == 1 && report.at("lexical_bindings") == 3 &&
                  report.at("captured_bindings") == 1,
              "incorrect bindings: " + report.dump());
    }
  }
}

void CheckFrames(const Analysis& analysis) {
  const auto report = analysis.Report("frame-method");
  for (const auto* key : {"frame_methods", "default_call_type_methods", "static_skipped"}) {
    Require(report.at(key) == 1, string("bad ") + key + ": " + report.dump());
  }
  Require(report.at("hidden_slots") == 3, "bad hidden slots: " + report.dump());
  Require(report.at("function_kinds").at(0) == 1, "missing initial function kind: " + report.dump());
  const auto underflow = analysis.Report("method", ExpectedStatus::One);
  Require(underflow.at("failed_frame_methods") == 1, "missing frame failure: " + underflow.dump());
}

void CheckDominators(const Analysis& analysis) {
  const auto report = analysis.Report("method");
  for (const auto* key : {"dominator_methods", "reachable_blocks", "static_skipped"}) {
    Require(report.at(key) == 1, string("bad ") + key + ": " + report.dump());
  }
  Require(report.at("failed") == 0, "unexpected failure: " + report.dump());
  const auto exception = analysis.Report("exception-method");
  Require(exception.at("reachable_blocks") == 1 && exception.at("blocks") == 3,
          "exception-only handlers counted as normally reachable: " + exception.dump());
}

void CheckReferences(const Analysis& analysis) {
  const auto report = analysis.Report("reference-method");
  for (const auto* key : {"reference_methods", "string_literals", "literal_arrays",
                          "literal_entries", "static_skipped"}) {
    Require(report.at(key) == 1, string("bad ") + key + ": " + report.dump());
  }
  Require(report.at("unique_references") == 2, "missing references: " + report.dump());
  const auto invalid = analysis.Report("invalid-reference", ExpectedStatus::Nonzero);
  Require(invalid.at("failed_reference_methods") == 1, "bad failure counts: " + invalid.dump());
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 5, "usage: analysis_cli_test stage index_fixture abc_scan inspector");
  const Analysis analysis{argv[1], fs::absolute(argv[2]).string(), fs::absolute(argv[3]).string(),
                          fs::absolute(argv[4]).string()};
  cli_fixture::Workspace workspace;
  if (analysis.stage == "environments") {
    CheckEnvironments(analysis);
  } else if (analysis.stage == "frames") {
    CheckFrames(analysis);
  } else if (analysis.stage == "dominators") {
    CheckDominators(analysis);
  } else if (analysis.stage == "references") {
    CheckReferences(analysis);
  } else {
    Require(false, "unknown stage: " + analysis.stage);
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
