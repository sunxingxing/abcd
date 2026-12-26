// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <filesystem>
#include <iostream>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>

namespace {
using Json = nlohmann::json;
using std::string;
using cli_fixture::Run;

struct Tools {
  string fixture;
  string scan;
  string inspect;
};

void Require(bool condition, const string& message) {
  if (!condition) throw std::runtime_error(message);
}

Json Inspect(const Tools& tools, const string& kind, const string& option,
             const string& manifest_name, bool expect_success, const string& status_error) {
  const auto root = std::filesystem::current_path();
  const auto directory = (root / kind).string();
  const auto manifest = (root / manifest_name).string();
  const auto created = Run({tools.fixture, directory, option});
  Require(created.status == 0, kind + ": fixture creation failed: " + created.output);
  const auto scanned = Run({tools.scan, manifest, "fixture", directory});
  Require(scanned.status == 0, kind + ": fixture classification failed: " + scanned.output);
  const auto result = Run({tools.inspect, manifest, "fixture", directory});
  Require((result.status == 0) == expect_success,
          kind + ": " + status_error + " (status " + std::to_string(result.status) + "): " +
              result.output);
  return Json::parse(result.output);
}

const Json& Failures(const Json& report) {
  const auto& failures = report.at("results").at(0).at("method_failures");
  Require(failures.is_array(), "invalid method failure diagnostics: " + report.dump());
  return failures;
}

void CheckDecode(const Tools& tools, bool flow, const string& kind) {
  const bool valid = kind == "method";
  const int methods = kind == "many-invalid-methods" ? 65 : 1;
  const auto report = Inspect(tools, kind, "--" + kind, kind + ".json",
                              valid, valid ? "valid body rejected" : "invalid opcode accepted");
  Require(report.at("indexed") == 1 && report.at("static_skipped") == 1 &&
              report.at("methods") == methods,
          kind + ": incorrect metadata counts: " + report.dump());
  const auto& instructions = report.at("instructions");
  const auto& failed = report.at("failed_methods");
  if (valid) {
    Require(report.at("decoded_methods") == 1 && instructions == 1 && failed == 0 &&
                report.at("failed") == 0,
            "incorrect valid decode counts: " + report.dump());
    if (flow) {
      Require(report.at("flow_methods") == 1 && report.at("failed_flow_methods") == 0 &&
                  report.at("blocks") == 1 && report.at("edges") == 0,
              "incorrect valid graph counts: " + report.dump());
    }
  } else {
    Require(failed == methods && report.at("decoded_methods") == 0 && report.at("failed") == 1,
            kind + ": incorrect failed decode counts: " + report.dump());
  }
  const auto diagnostics = Failures(report).size();
  Require(failed == diagnostics, kind + ": method failure diagnostics were lost: " +
                                     std::to_string(diagnostics) + "/" + failed.dump());
}

void CheckFlow(const Tools& tools) {
  const auto report = Inspect(tools, "fallthrough", "--fallthrough-method", "flow.json",
                              false, "accepted fall-off-end method");
  Require(report.at("decoded_methods") == 1 && report.at("failed_methods") == 0 &&
              report.at("flow_methods") == 0 && report.at("failed_flow_methods") == 1,
          "flow failure confused with decode failure: " + report.dump());
  Require(Failures(report).at(0).at("stage") == "normal_flow",
          "flow diagnostic stage missing: " + report.dump());

  for (const string kind : {"mixed-methods", "mixed-methods-reversed"}) {
    const auto mixed = Inspect(tools, kind, "--" + kind, kind + ".json",
                               false, "mixed failures accepted");
    Require(mixed.at("results").at(0).at("outcome") == "body_failure" &&
                mixed.at("failed_methods") == 1 && mixed.at("failed_flow_methods") == 1 &&
                Failures(mixed).size() == 2,
            kind + ": mixed stages must report earliest failed stage: " + mixed.dump());
  }
}

void CheckExceptions(const Tools& tools) {
  const auto report = Inspect(tools, "exceptions", "--exception-method", "exceptions.json",
                              true, "exception inspection failed");
  Require(report.at("dispatch_methods") == 1 && report.at("failed_dispatch_methods") == 0 &&
              report.at("dispatch_spans") == 1 && report.at("protected_blocks") == 1 &&
              report.at("protected_instructions") == 2 && report.at("flow_methods") == 1 &&
              report.at("blocks") == 3 && report.at("try_regions") == 1 &&
              report.at("catch_handlers") == 2 && report.at("stage") == "exception_dispatch" &&
              report.at("results").at(0).at("outcome") == "dispatch_built",
          "incorrect exception dispatch counts: " + report.dump());
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 5, "usage: decode_flow_cli_test decode|flow|exceptions index_fixture abc_scan "
                     "abc_decode|abc_flow|abc_exceptions");
  const string mode = argv[1];
  Require(mode == "decode" || mode == "flow" || mode == "exceptions", "unknown mode: " + mode);
  const Tools tools{argv[2], argv[3], argv[4]};
  cli_fixture::Workspace workspace;
  for (const auto* kind : {"method", "invalid-method", "many-invalid-methods"}) {
    CheckDecode(tools, mode != "decode", kind);
  }
  if (mode != "decode") CheckFlow(tools);
  if (mode == "exceptions") CheckExceptions(tools);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
