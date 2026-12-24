// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_DOMINATORS_H_
#define ABCD_ANALYSIS_DOMINATORS_H_

#include <cstddef>
#include <optional>
#include <span>
#include <utility>

#include "abcd/analysis/normal_flow.h"
#include "abcd/graph/dominance.h"

namespace abcd::analysis {
struct ExceptionFlow;
struct ValueProgram;
using graph::DominatorNode;
using graph::DominatorTree;
using graph::DominatorWork;
using graph::DominatorError;
using graph::DominatorResult;
using graph::DominatorAdjacency;

// Simple Lengauer-Tarjan with iterative path compression: O((B+E) log B),
// O(B+E) additional storage.
// Includes the supplied normal/resume edges, NOT missing exception dispatch.
// Root and unreachable nodes have no parent; begin distinguishes reachability.
// Do not use this normal-only result as dominance over exceptional execution.
[[nodiscard]] DominatorResult BuildNormalDominators(
    const NormalFlow& graph, BlockId entry = {});
// Borrow the complete topology in its owning representation. A ValueProgram
// includes any exception edges represented in its working blocks.
[[nodiscard]] DominatorResult BuildValueDominators(
    const ValueProgram&, BlockId entry = {});
[[nodiscard]] DominatorResult BuildExceptionDominators(
    const ExceptionFlow&, BlockId entry = {});
// The transposed graph adds a virtual exit after the last original block.
// Its predecessor traversal borrows the original successor rows.
[[nodiscard]] DominatorResult BuildNormalPostdominators(
    const NormalFlow&);
[[nodiscard]] DominatorResult BuildValuePostdominators(
    const ValueProgram&);
[[nodiscard]] DominatorResult BuildDominators(
    DominatorAdjacency graph,BlockId entry = {});
// The caller already grouped typed (source, target) arcs by source.
[[nodiscard]] DominatorResult BuildGroupedArcDominators(
    std::span<const std::uint32_t> offsets, std::span<const std::pair<BlockId, BlockId>> arcs,
    BlockId entry = {});

struct DominatorEdge {
  BlockId source;
  std::uint32_t successor;
  auto operator<=>(const DominatorEdge&) const = default;
};
struct EdgeDominance {
  std::vector<std::optional<DominatorEdge>> entry_edges;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  [[nodiscard]] bool Dominates(const DominatorTree& tree, DominatorEdge edge,
                               BlockId target, BlockId descendant) const;
};
// Index original successor ordinals, including parallel edges, against the
// dominator tree of the same unchanged graph and entry. O(B+E) construction,
// O(B) storage, O(1) query. Include exceptional arcs in the input when they
// can bypass an edge. This proves dominance, not control dependence or the
// freshness of a fact across a cycle.
[[nodiscard]] std::variant<EdgeDominance, DominatorError> BuildEdgeDominance(
    DominatorAdjacency graph, const DominatorTree& tree, BlockId entry = {});
[[nodiscard]] std::variant<EdgeDominance, DominatorError> BuildValueEdgeDominance(
    const ValueProgram& graph, const DominatorTree& tree, BlockId entry = {});
[[nodiscard]] std::variant<EdgeDominance, DominatorError> BuildExceptionEdgeDominance(
    const ExceptionFlow& graph, const DominatorTree& tree, BlockId entry = {});
}  // namespace abcd::analysis
#endif
