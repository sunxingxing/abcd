// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <string_view>

namespace cli_fixture {
// Do not let a second driver overwrite evidence for the same test run.
// Only remove an incomplete file created by this invocation.
inline void WriteEvidenceFile(const std::filesystem::path& path, std::string_view data) {
  auto* output = std::fopen(path.string().c_str(), "wbx");
  if (!output) throw std::runtime_error("cannot exclusively create " + path.string());
  const auto written = std::fwrite(data.data(), 1, data.size(), output);
  const auto status = std::fclose(output);
  if (written != data.size() || status != 0) {
    std::filesystem::remove(path);
    throw std::runtime_error("write " + path.string());
  }
}
}  // namespace cli_fixture
