// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_EXCEPTION_DOMINANCE_H_
#define ABCD_ANALYSIS_EXCEPTION_DOMINANCE_H_

#include "abcd/analysis/completion_relation.h"
#include "abcd/analysis/dominators.h"

namespace abcd::analysis::detail {
struct ExceptionAdjacency {
  const ExceptionFlow& graph;
  std::size_t Size() const { return graph.nodes.size(); }
  bool Valid(std::size_t node) const {
    return graph.nodes[node].successor_count <= graph.nodes[node].successors.size();
  }
  std::size_t Count(std::size_t node) const { return graph.nodes[node].successor_count; }
  BlockId Target(std::size_t node, std::size_t edge) const {
    return {graph.nodes[node].successors[edge].target.value};
  }
};
// The producer owns the incoming index for this exact flow. Each physical
// (source, ordinal) appears once in the row of its target, including Catch.
DominatorResult BuildExceptionDominatorsWithIncoming(const ExceptionFlow&,
    std::span<const std::uint32_t> offsets, std::span<const CompletionEdge> edges,
    DominatorBudget);
}
#endif
