// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <set>
#include <nlohmann/json.hpp>

namespace readability {
// Compare the serialized views independently of the exporter's merge.
// Reading notes may explain a transfer but cannot establish new targets.
inline bool CorrespondingCalls(const nlohmann::json& summary, const nlohmann::json& reading) {
  if (!summary.is_array() || !reading.is_array() || summary.size() != reading.size()) return false;
  std::set<nlohmann::json::number_unsigned_t> sites;
  for (std::size_t i = 0; i < summary.size(); ++i) {
    const auto& edge = summary.at(i);
    const auto& view = reading.at(i);
    if (!edge.is_object() || !view.is_object() || !edge.contains("byte_offset") ||
        !edge.at("byte_offset").is_number_unsigned() ||
        !sites.insert(edge.at("byte_offset").get<nlohmann::json::number_unsigned_t>()).second ||
        !edge.contains("tail") || !edge.at("tail").is_boolean()) return false;
    for (const auto& [key, fact] : edge.items()) {
      const auto value = view.find(key);
      if (value == view.end() || value->type() != fact.type() || *value != fact) return false;
    }
    for (const auto* key : {"target_source", "transfer_owner", "transfer_resolution",
                            "target_evidence", "implementation"})
      if (!edge.contains(key)) return false;
    for (const auto* key : {"target_va", "target_register", "target_input", "target_section",
                            "target_offset", "address_domain", "conditional_transfer", "function",
                            "entry_symbol", "link_symbol", "candidate_group", "forwarded_group"})
      if (view.contains(key) && !edge.contains(key)) return false;
  }
  return true;
}
}  // namespace readability
