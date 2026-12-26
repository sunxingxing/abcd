// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "isa/event_correspondence.h"

#include <filesystem>
#include <map>
#include <set>
#include <string>

namespace isa_oracle {
using Catalog = std::map<unsigned, Json>;
Catalog ReadCatalog(const std::string& probe, const std::filesystem::path& generated);
void ValidateEncoding(const Json& instruction, const Json& spec);
void ValidateRegistry(const Json& entry, const std::string& digest, const std::set<unsigned>& seen);
bool ValidateNonExecutable(const Json& entry, const Json& instruction, const std::filesystem::path& root);
void ValidateCTestReport(const std::string& xml, const std::string& test);
}  // namespace isa_oracle
