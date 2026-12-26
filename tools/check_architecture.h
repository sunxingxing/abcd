// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace abcd::architecture {
std::vector<std::string> Check(const std::filesystem::path& root);
}  // namespace abcd::architecture
