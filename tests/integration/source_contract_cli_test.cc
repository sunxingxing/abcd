// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <algorithm>
#include <exception>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunSeparate;
using Json = nlohmann::json;
using std::string;
using Args = std::vector<string>;

constexpr int kExportArguments = 13;
constexpr int kInspectArguments = 0;
constexpr int kRemovedOption = 0;
constexpr char kDomain[] = "abcd::tools::SourceOptionError";
constexpr char kContract[] = "language_source_v10";
constexpr char kOutput[] = "rejected/must-not-exist";
const Args removed{"--language-arithmetic", "--language-numeric", "--language-constructors"};

Args Lines(const string& text) {
  Args rows;
  std::istringstream stream(text);
  for (string row; std::getline(stream, row);) {
    if (row.ends_with('\r')) row.pop_back();
    rows.push_back(row);
  }
  return rows;
}

void CheckUsage(const Args& rows) {
  Require(std::any_of(rows.begin(), rows.end(), [](const string& row) { return row.starts_with("usage:"); }),
          "missing usage diagnostic");
}

std::vector<Json> Diagnostics(const Args& rows) {
  std::vector<Json> diagnostics;
  for (const auto& row : rows) {
    if (row.starts_with('{')) diagnostics.push_back(Json::parse(row));
  }
  Require(!diagnostics.empty(), "missing JSON diagnostics");
  return diagnostics;
}

const Json& RemovedFailure(const std::vector<Json>& diagnostics) {
  const auto found = std::find_if(diagnostics.begin(), diagnostics.end(), [](const Json& row) {
    return row.value("domain", "") == kDomain;
  });
  Require(found != diagnostics.end(), "missing SourceOptionError");
  Require(found->at("value") == kRemovedOption, found->dump());
  return *found;
}

cli_fixture::SeparateResult Reject(Args command, const Args& options, bool require_silence = true) {
  command.insert(command.end(), options.begin(), options.end());
  auto result = RunSeparate(command);
  if (result.status == 0 || (require_silence && !result.output.empty())) {
    throw std::runtime_error(Json(command).dump() + " status " + std::to_string(result.status) +
                             " stdout: " + result.output + " stderr: " + result.error);
  }
  Require(!fs::exists(kOutput) && !fs::exists("unused") && fs::is_empty("rejected"), "unexpected write: " + Json(command).dump());
  return result;
}

struct Suite {
  string structure, semantic, fixture;
  Args inspectors;

  void CheckTail(const Args& tail) const {
    enum class Mode { kLegacy, kNamed, kSemantic };
    for (auto mode : {Mode::kLegacy, Mode::kNamed, Mode::kSemantic}) {
      Args command{structure, "missing.abc", kOutput};
      if (mode == Mode::kNamed) command = {structure, "decompile", "missing.abc", "-o", kOutput};
      if (mode == Mode::kSemantic) command = {semantic, "missing.abc", "300"};
      const auto result = Reject(command, tail);
      const auto rows = Lines(result.error);
      const auto diagnostics = Diagnostics(rows);
      if (mode == Mode::kNamed) {
        Require(result.status == 2 && std::find(rows.begin(), rows.end(), "See 'abcd decompile --help'.") != rows.end(),
                result.error);
      } else {
        if (mode == Mode::kLegacy) CheckUsage(rows);
        Require(diagnostics.back().at("error") == (mode == Mode::kLegacy ? kExportArguments : kInspectArguments),
                result.error);
      }
      const auto& failure = RemovedFailure(diagnostics);
      const auto option = failure.at("option").get<string>();
      Require(std::find(removed.begin(), removed.end(), option) != removed.end(), result.error);
      Require(failure.at("message").get<string>().find("removed option") != string::npos, result.error);
    }
  }

  void CheckRemoved() const {
    for (const auto& option : removed) {
      CheckTail({option});
      CheckTail({"--value-source", option});
      CheckTail({option, "--value-source"});
      CheckTail({option, option});
      CheckTail({option, "--language-source"});
      CheckTail({"--language-source", option});
      for (const auto& second : removed) {
        if (option == second) continue;
        CheckTail({option, second});
        for (const auto& third : removed) {
          if (third != option && third != second) CheckTail({option, second, third});
        }
      }
      for (const auto& inspector : inspectors) {
        const auto result = Reject({inspector}, {option, "missing", "unused"});
        const auto failure = Json::parse(result.error);
        Require(failure.at("domain") == kDomain && failure.at("value") == kRemovedOption &&
                    failure.at("option") == option, result.error);
      }
    }
    const string host = "--host-construct-apply";
    const auto result = Reject({structure, fixture, kOutput}, {"--value-source", host, "oldBinding"}, false);
    const auto diagnostics = Diagnostics(Lines(result.error));
    const auto& failure = RemovedFailure(diagnostics);
    Require(failure.at("option") == host && failure.at("message").get<string>().find("automatically") != string::npos,
            result.error);
  }

  void CheckSelectors() const {
    for (bool exporting : {true, false}) {
      const Args command = exporting ? Args{structure, "missing.abc", "unused-output"}
                                     : Args{semantic, "missing.abc", "300"};
      std::vector<Args> options{{"--source"}, {"--shared-source"}, {"--value-source", "--value-source"},
                                {"--value-source", "--language-source", "--language-source"}};
      if (!exporting) {
        options.insert(options.end(), {{"--function-source", "--record-source"},
                                       {"--instructions", "--record-source"},
                                       {"--conditional-values", "--conditional-family"},
                                       {"--conditional-family", "--value-source"},
                                       {"--family-source-draft", "--record-source"}});
      }
      for (const auto& tail : options) {
        const auto result = Reject(command, tail);
        const auto rows = Lines(result.error);
        if (exporting) CheckUsage(rows);
        Require(!rows.empty() && Json::parse(rows.back()).at("error") ==
                    (exporting ? kExportArguments : kInspectArguments), result.error);
        Require(!fs::exists("unused-output"), "unexpected selector output");
      }
    }
  }

  void CheckIdentity() const {
    auto manifest = [&](const string& root, bool alias) {
      Args command{structure, fixture, root, "--value-source"};
      if (alias) command.push_back("--language-source");
      const auto result = RunSeparate(command);
      Require(result.status == 0, result.error);
      auto value = Json::parse(Read(fs::path(root) / "manifest.json"));
      Require(value.at("source_contract") == kContract, value.dump());
      return value;
    };
    const auto original = manifest("default", false);
    Require(original == manifest("alias", true), "source manifests differ");
    const Json* first = nullptr;
    for (const auto& record : original.at("records")) {
      if (!record.contains("source_status") || record.at("source_status") != 0) continue;
      if (!first) first = &record;
      const auto source = record.at("source").get<string>();
      Require(Read(fs::path("default") / source) == Read(fs::path("alias") / source), source);
    }
    Require(first != nullptr, "no complete source");
    const auto metadata = Json::parse(Read(fs::path("default") / first->at("metadata").get<string>()));
    const auto& entity = metadata.at("methods").at(0).at("entity");
    const auto method = entity.is_string() ? entity.get<string>() : entity.dump();
    auto report = [&](bool alias) {
      Args command{semantic, fixture, method, "--record-source"};
      if (alias) command.push_back("--language-source");
      const auto result = RunSeparate(command);
      Require(result.status == 0, result.error);
      auto value = Json::parse(result.output);
      Require(value.at("source_contract") == kContract && value.at("source_complete") == true, result.output);
      // Process resource measurements are observations, not contract identity.
      value.erase("peak_rss_bytes");
      return value;
    };
    const auto baseline = report(false);
    Require(baseline == report(true), "record source reports differ");
  }
};
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 8, "usage: source_contract_cli_test structure semantic fixture scan capability index modules");
  const Suite suite{argv[1], argv[2], argv[3], {argv[4], argv[5], argv[6], argv[7]}};
  cli_fixture::Workspace workspace;
  // Capture files stay outside the directory that must remain empty.
  Require(fs::create_directory("rejected"), "cannot create rejection workspace");
  suite.CheckRemoved();
  suite.CheckSelectors();
  suite.CheckIdentity();
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
