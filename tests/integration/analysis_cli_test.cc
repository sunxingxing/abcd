// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <filesystem>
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

enum class ExpectedStatus { Success, One, Nonzero };

struct Analysis {
  string stage;
  string fixture;
  string scan;
  string inspect;

  std::vector<string> Prepare(const string& mode) const {
    const auto root = fs::current_path();
    const bool separate = stage == "references";
    const auto corpus = (root / (separate ? mode : stage)).string();
    const auto manifest = (separate ? root / (mode + ".json") : root / stage / "index.json").string();
    const auto context = stage + " --" + mode;
    const auto created = Run({fixture, corpus, "--" + mode});
    Require(created.status == 0, context + ": fixture failed: " + created.output);
    const auto scanned = Run({scan, manifest, "fixture", corpus});
    Require(scanned.status == 0, context + ": scan failed: " + scanned.output);
    return {inspect, manifest, "fixture", corpus};
  }

  Json Report(const string& mode, ExpectedStatus expected = ExpectedStatus::Success) const {
    const auto result = Run(Prepare(mode));
    const auto context = stage + " --" + mode;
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

void CheckCreationSites(const Json& report, const string& mode) {
  if (mode == "source-exception") {
    Require(report.at("creation_rejected_methods") == 1,
            "missing environment rejection: " + report.dump());
  } else if (mode == "environment-method" || mode == "capture-summary") {
    const bool summary = mode == "capture-summary";
    Require(report.at("capture_summary_methods") == 1 &&
                report.at("capture_unique_slots") == (summary ? 2 : 1) &&
                report.at("capture_access_sites") == (summary ? 3 : 1),
            mode + ": incorrect capture summary: " + report.dump());
  } else if (mode == "creation-unreachable") {
    Require(report.at("creation_sites") == 1 && report.at("creation_unreachable_sites") == 1 &&
                report.at("creation_bound_sites") == 0 && report.at("creation_failed_sites") == 0,
            "unreachable creation was bound: " + report.dump());
  } else {
    Require(report.at("creation_sites") == 2, "lost distinct creation sites: " + report.dump());
    if (mode == "creation-method") {
      Require(report.at("creation_bound_sites") == 2 && report.at("creation_failed_sites") == 0 &&
                  report.at("creation_local_captures") == 1 &&
                  report.at("creation_external_captures") == 1,
              "incorrect capture contexts: " + report.dump());
    } else {
      Require(report.at("creation_bound_sites") == 0 && report.at("creation_failed_sites") == 2,
              "non-method target accepted: " + report.dump());
    }
  }
}

void CheckCreations(const Analysis& analysis) {
  for (const string mode : {"creation-method", "creation-nonmethod", "creation-unreachable",
                            "environment-method", "capture-summary", "source-exception",
                            "invalid-method"}) {
    const bool invalid = mode == "invalid-method";
    const auto report = analysis.Report(mode, invalid ? ExpectedStatus::One : ExpectedStatus::Success);
    Require(report.at("static_skipped") == 1, mode + ": static exclusion lost: " + report.dump());
    if (invalid) continue;

    const auto snapshots = report.at("method_capture_results").get<std::size_t>();
    const auto refused = report.at("method_capture_failures").get<std::size_t>();
    Require(report.at("creation_methods") == snapshots + refused,
            mode + ": unaccounted method capture results: " + report.dump());
    const auto& obstacles = report.at("method_capture_obstacles");
    Require(obstacles.is_array(), mode + ": invalid capture obstacles: " + report.dump());
    if (mode == "creation-nonmethod") {
      Require(refused == 1 && obstacles.size() == 1 && obstacles.at(0).at("category") == "target" &&
                  obstacles.at(0).at("count") == 1,
              "invalid snapshot target accepted: " + report.dump());
    } else {
      Require(refused == 0 && obstacles.empty(), mode + ": unexpected snapshot refusal: " + report.dump());
    }
    CheckCreationSites(report, mode);
  }
}

void CheckModules(const Analysis& analysis) {
  const auto record = analysis.Report("module-record");
  for (const auto* key : {"modules", "checked_records", "merged_files", "static_skipped"}) {
    Require(record.at(key) == 1, string("bad ") + key + ": " + record.dump());
  }
  Require(record.at("failed_module_records") == 0, "module failure: " + record.dump());

  const auto bundle = analysis.Report("method");
  Require(bundle.at("bundle_files") == 1 && bundle.at("failed_module_records") == 0,
          "bundle diagnostic lost: " + bundle.dump());

  // All descriptor choices must inspect the same scanned bundle.
  const auto command = analysis.Prepare("bundle-module");
  const auto missing = Run(command);
  Require(missing.status != 0, "missing descriptor was guessed: " + missing.output);
  const auto inspect = [&](const string& descriptor) {
    auto args = command;
    args.insert(args.begin() + 1, {"--bundle-descriptor", descriptor});
    return Run(args);
  };
  const auto selected = inspect("ignored");
  Require(selected.status == 0, "explicit descriptor failed: " + selected.output);
  const auto report = Json::parse(selected.output);
  Require(report.at("bundle_descriptor") == "ignored", "descriptor provenance missing: " + selected.output);
  for (const auto* key : {"bundle_files", "checked_records", "modules"}) {
    Require(report.at(key) == 1, string("bad bundle ") + key + ": " + selected.output);
  }
  const auto invalid = inspect("entry.abc");
  Require(invalid.status != 0, "selected invalid field was ignored: " + invalid.output);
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
  } else if (analysis.stage == "creations") {
    CheckCreations(analysis);
  } else if (analysis.stage == "modules") {
    CheckModules(analysis);
  } else {
    Require(false, "unknown stage: " + analysis.stage);
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
