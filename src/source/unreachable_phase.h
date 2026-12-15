// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_UNREACHABLE_PHASE_H_
#define ABCD_SOURCE_UNREACHABLE_PHASE_H_

#include "abcd/analysis/value_ir.h"
#include "abcd/analysis/semantic_ir.h"

namespace abcd::source {
// The caller proves original flow unreachability. Match the phased import's
// retained location to that same Before node, never to an optimized-away use.
inline bool MatchesUnreachablePhase(const analysis::ValueProgram& graph, std::size_t site,
    analysis::ExceptionNodeId before, const analysis::SemanticInstruction& instruction) {
  using namespace analysis;
  if (site >= graph.input.sites.size()) return false;
  const auto id = graph.input.sites[site];
  if (!id || id->value >= graph.ops.size()) return false;
  const auto& op = graph.ops[id->value];
  if (op.block.value >= graph.phases.size() || op.origin.value >= graph.origins.size() ||
      op.life != ValueLife::kRemoved || !std::holds_alternative<ValueNop>(op.operation)) return false;
  const auto& phase = graph.phases[op.block.value];
  const auto& origin = graph.origins[op.origin.value];
  return phase.input == before && phase.phase == ExceptionPhase::kBefore &&
      phase.reachability == PhaseReachability::kUnreachable && phase.operation == id &&
      origin.site.value == site && origin.pc == instruction.pc && origin.original == instruction.origin &&
      origin.disposition == OriginDisposition::kRetained;
}
}  // namespace abcd::source
#endif
