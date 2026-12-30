// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <map>
#include <nlohmann/json.hpp>

namespace readability {
// Compare the serialized views independently of the exporter's merge.
// Reading notes may explain a transfer but cannot establish new targets.
inline bool CorrespondingCalls(const nlohmann::json& summary, const nlohmann::json& reading) {
  if (!summary.is_array() || !reading.is_array() || summary.size() != reading.size()) return false;
  using Offset = nlohmann::json::number_unsigned_t;
  std::map<Offset, bool> sites;
  for (std::size_t i = 0; i < summary.size(); ++i) {
    const auto& edge = summary.at(i);
    const auto& view = reading.at(i);
    if (!edge.is_object() || !view.is_object() || !edge.contains("byte_offset") ||
        !edge.at("byte_offset").is_number_unsigned() ||
        !edge.contains("tail") || !edge.at("tail").is_boolean() ||
        !sites.emplace(edge.at("byte_offset").get<Offset>(), edge.at("tail").get<bool>()).second ||
        edge.contains("target_observation")) return false;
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
  // Layout order need not coincide with dominance. Check references
  // against the complete function, including backward control edges.
  for (const auto& view : reading) {
    const auto observation = view.find("target_observation");
    if (observation == view.end()) continue;
    if (!observation->is_object() || !observation->contains("definition_offset") ||
        !observation->at("definition_offset").is_number_unsigned() ||
        !observation->contains("evaluation") || observation->at("evaluation") != "normal_return" ||
        !view.contains("target_register") || !observation->contains("register") ||
        view.at("target_register") != observation->at("register") ||
        view.at("target_source") != "indirect" || view.at("transfer_resolution") != "unknown" ||
        view.contains("target_input")) return false;
    if (const auto slot = observation->find("source_register"); slot != observation->end()) {
      if (!slot->is_number_unsigned() || *slot == observation->at("register")) return false;
    }
    const auto source = sites.find(observation->at("definition_offset").get<Offset>());
    if (source == sites.end() || source->second) return false;
  }
  return true;
}
}  // namespace readability
