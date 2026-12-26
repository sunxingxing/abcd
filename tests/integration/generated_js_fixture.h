// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "cli_fixture.h"

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace generated_js {
using Json = nlohmann::json;
using cli_fixture::Require;
using std::string;

// Resolve paths before Workspace switches to its private directory.
struct Fixture {
  string generator;
  string node;
  cli_fixture::Workspace workspace;

  Fixture(const char* tool, const char* runtime)
      : generator(std::filesystem::absolute(tool).string()),
        node(std::filesystem::path(runtime).has_parent_path()
                 ? std::filesystem::absolute(runtime).string() : runtime) {}

  void Emit(const string& option, const char* file) const {
    cli_fixture::RunTo({generator, option}, file);
  }

  Json Observe(const string& program, const std::vector<string>& args = {}) const {
    std::vector<string> command{node, "--input-type=module", "--eval", program};
    command.insert(command.end(), args.begin(), args.end());
    return Json::parse(cli_fixture::RunChecked(command));
  }
};
}  // namespace generated_js
