// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <filesystem>
#include <optional>
#include <string_view>

#include "abcd/corpus/abc_file.h"
namespace abcd::tools {
std::optional<int> TryNative(const corpus::AbcFile& file,
                             const std::filesystem::path* output, bool json,
                             bool strict, std::string_view profile = {});
}
