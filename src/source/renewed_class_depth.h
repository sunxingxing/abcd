// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "abcd/analysis/environment_flow.h"
#include "abcd/analysis/environment_renewal.h"

namespace abcd::source {
// Renewal SSA indexes tokens by physical depth from entry, including phi
// tokens. Only the chain beyond all local frames is shared across arrivals.
// A projection excluding arrivals still needs the independent frame proof.
inline std::optional<std::uint32_t> RenewedClassDepth(const analysis::EnvironmentFlow& env,
    analysis::ExceptionNodeId phase) {
  if (!env.renewal || (env.demand && !env.demand->alternative_arrivals.empty())) return {};
  const auto& proof = env.renewal->proof;
  if (!proof.alternative_arrivals.empty() || phase.value >= proof.current.size() ||
      !proof.current[phase.value]) return {};
  const auto token = proof.current[phase.value]->value;
  if (token >= proof.tokens.size()) return {};
  return proof.tokens[token].depth;
}
}  // namespace abcd::source
