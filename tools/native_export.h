// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <filesystem>
#include <span>
#include <variant>
#include <string_view>

#include "abcd/corpus/abc_file.h"
namespace abcd::tools {
// A completed command or a request to continue with the validating ABC reader.
struct AbcInput {};
using DispatchResult = std::variant<AbcInput, int>;
DispatchResult DispatchInput(const corpus::AbcFile& file,
                             const std::filesystem::path* output, bool json,
                             bool strict, std::string_view profile,
                             std::string_view record_option,
                             std::span<const std::filesystem::path> providers = {});
}
