// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace isa_oracle {
// Recreate the recorded relative source path inside the test workspace.
// Only the compiler and the single output path may differ from the manifest.
inline void ReplayFixture(const std::filesystem::path& compiler, const Json& entry,
                          const std::filesystem::path& source, const std::filesystem::path& directory,
                          const std::filesystem::path& rebuilt) {
  auto command = entry.at("command").get<std::vector<std::string>>();
  const auto input = directory / source.filename();
  // Some SDK revisions record the optimization flag after the input.
  // Preserve the original argument order and require exactly one source.
  cli_fixture::Require(command.size() >= 3, "missing recorded arguments");
  const auto source_position = command.size() - (command.back().starts_with("--opt-level=") ? 2 : 1);
  const auto recorded = input.generic_string();
  cli_fixture::Require(command[source_position] == recorded &&
                       std::ranges::count(command, recorded) == 1, "invalid recorded input");
  std::filesystem::create_directories(directory);
  std::filesystem::copy_file(source, input, std::filesystem::copy_options::overwrite_existing);
  command.front() = compiler.string();
  command[source_position] = std::filesystem::relative(input).generic_string();
  int outputs = 0;
  for (auto& arg : command) {
    if (!arg.starts_with("--output=")) continue;
    ++outputs;
    arg = "--output=" + std::filesystem::relative(rebuilt).generic_string();
  }
  cli_fixture::Require(outputs == 1, "expected one recorded output");
  cli_fixture::RunChecked(command);
  cli_fixture::Require(FileDigest(rebuilt) == entry.at("sha256").get<std::string>(),
                       "SDK replay mismatch: " + rebuilt.string());
}

}  // namespace isa_oracle
