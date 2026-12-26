// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>

namespace isa_oracle {
using Json = nlohmann::json;

struct ProbeEvents {
  Json keys, rows;
};
ProbeEvents ReadEvents(const std::filesystem::path& directory, const std::string& probe,
                       const std::string& abc);

// Ignore concrete locations while keeping nested operation identities.
Json EventSignature(const Json& row);

// Keys map decimal method IDs to [encoded_name, initial_kind, parameter_slots].
// Both row arrays contain instruction events in probe order. Return witnesses
// only for entire, uniquely paired methods with matching control topology.
Json CompareEvents(const Json& original_keys, const Json& recompiled_keys,
                   const Json& original_rows, const Json& recompiled_rows);
}  // namespace isa_oracle
