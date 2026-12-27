// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <filesystem>
#include <iosfwd>
#include <nlohmann/json_fwd.hpp>

namespace readability {
// Applied after export and execution. The product never reads review data.
void Assess(nlohmann::json& report, std::istream& reviews);
void Assess(nlohmann::json& report, const std::filesystem::path& directory);
}  // namespace readability
