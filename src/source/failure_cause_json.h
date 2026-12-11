// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FAILURE_CAUSE_JSON_H_
#define ABCD_SOURCE_FAILURE_CAUSE_JSON_H_

#include "abcd/source/source_route.h"
#include "tree_failure_json.h"

namespace abcd::source {
inline nlohmann::json FailureCausesJson(const FailureCauseChain& chain) {
  auto causes = nlohmann::json::array();
  for (const auto& cause : chain.View())
    causes.push_back({{"domain", cause.domain}, {"value", cause.value}});
  return causes;
}

inline void WriteFailureCauses(nlohmann::json& target, const FailureCauseChain& chain) {
  target["causes"] = FailureCausesJson(chain);
  target["causes_truncated"] = chain.truncated;
}

inline std::optional<FailureCauseChain> ParseFailureCauses(const nlohmann::json& source) {
  const auto causes = source.find("causes");
  const auto truncated = source.find("causes_truncated");
  if (causes == source.end() || !causes->is_array() || causes->size() > kMaxFailureCauses ||
      truncated == source.end() || !truncated->is_boolean()) return {};
  FailureCauseChain result;
  for (const auto& cause : *causes) {
    if (!cause.is_object() || cause.size() != 2) return {};
    const auto domain = cause.find("domain");
    std::uint32_t value;
    if (domain == cause.end() || !domain->is_string() || domain->get_ref<const std::string&>().empty() ||
        !FailureNumber(cause, "value", value)) return {};
    result.Append({domain->get<std::string>(), value});
  }
  result.truncated = truncated->get<bool>();
  if (result.truncated && result.count != kMaxFailureCauses) return {};
  return result;
}
}  // namespace abcd::source
#endif
