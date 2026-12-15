// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_UNREACHABLE_PHASE_H_
#define ABCD_SOURCE_UNREACHABLE_PHASE_H_

#include "abcd/analysis/value_ir.h"
#include "abcd/analysis/semantic_ir.h"

namespace abcd::source {
// Only original unreachable imports retain a location without a live operation.
// The caller separately proves reachability against the original flow.
inline bool MatchesUnreachableOperation(const analysis::ValueProgram& graph, std::size_t site,
    const analysis::SemanticInstruction& instruction) {
  using namespace analysis;
  if (site >= graph.input.sites.size()) return false;
  const auto id = graph.input.sites[site];
  if (!id || id->value >= graph.ops.size()) return false;
  const auto& op = graph.ops[id->value];
  if (op.origin.value >= graph.origins.size() ||
      op.life != ValueLife::kRemoved || !std::holds_alternative<ValueNop>(op.operation)) return false;
  const auto& origin = graph.origins[op.origin.value];
  return origin.site.value == site && origin.pc == instruction.pc && origin.original == instruction.origin &&
      origin.disposition == OriginDisposition::kRetained;
}

// The caller proves original flow unreachability. Match the phased import's
// retained location to that same Before node, never to an optimized-away use.
inline bool MatchesUnreachablePhase(const analysis::ValueProgram& graph, std::size_t site,
    analysis::ExceptionNodeId before, const analysis::SemanticInstruction& instruction) {
  using namespace analysis;
  if (!MatchesUnreachableOperation(graph, site, instruction)) return false;
  const auto id = graph.input.sites[site];
  const auto& op = graph.ops[id->value];
  if (op.block.value >= graph.phases.size()) return false;
  const auto& phase = graph.phases[op.block.value];
  return phase.input == before && phase.phase == ExceptionPhase::kBefore &&
      phase.reachability == PhaseReachability::kUnreachable && phase.operation == id;
}
}  // namespace abcd::source
#endif
