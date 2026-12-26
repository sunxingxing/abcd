// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace call_layout {
struct Layout {
  std::string name;
  std::vector<std::string> order;
  std::string program;
};

std::vector<Layout> Programs();
void CheckSource(unsigned i, const Layout& layout, const nlohmann::json& rows,
                 const std::vector<std::string>& sources);
void CheckResults(unsigned i, std::string_view actual);
void CheckTrace(unsigned i, const std::string& name, std::string_view actual, bool big,
                const std::filesystem::path& evidence);
}  // namespace call_layout
