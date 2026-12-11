// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_DOMINATORS_H_
#define ABCD_ANALYSIS_DOMINATORS_H_

#include "abcd/memory_limit.h"
#include <optional>
#include <span>
#include <utility>

#include "abcd/analysis/normal_flow.h"

namespace abcd::analysis {
struct ExceptionFlow;
struct ValueProgram;
struct DominatorNode {
  std::optional<BlockId> parent;
  // Zero means unreachable. Reachable subtrees occupy [begin, end).
  std::uint32_t begin = 0;
  std::uint32_t end = 0;
};
struct DominatorWork {
  std::uint64_t steps = 0;
  std::uint64_t edge_visits = 0;
  std::uint64_t eval_steps = 0;
  std::size_t allocated_bytes = 0;
};
struct DominatorTree {
  std::vector<DominatorNode> nodes;
  DominatorWork work;
  // Computed by the same DFS from the tree's entry, over the supplied edges.
  // A default tree carries no proof that the reachable subgraph is acyclic.
  bool entry_reaches_cycle = true;
  [[nodiscard]] bool Dominates(BlockId ancestor, BlockId descendant) const;
};
enum class DominatorError {
  kEmptyGraph,
  kInvalidEntry,
  kInvalidEdge,
  kWorkLimit,
  kResourceLimit
};
struct DominatorBudget {
  std::size_t bytes = kProcessMemoryBytes;
  // Existing input analyzers retain their historical allowance when absent.
  // Working-IR verification supplies its remaining shared work quota.
  std::optional<std::uint64_t> work;
};
using DominatorResult = std::variant<DominatorTree, DominatorError>;

// Simple Lengauer-Tarjan with iterative path compression: O((B+E) log B),
// O(B+E) additional storage. Budget includes result and simultaneous scratch.
// Includes the supplied normal/resume edges, NOT missing exception dispatch.
// Root and unreachable nodes have no parent; begin distinguishes reachability.
// Do not use this normal-only result as dominance over exceptional execution.
[[nodiscard]] DominatorResult BuildNormalDominators(
    const NormalFlow& graph, BlockId entry = {}, DominatorBudget budget = {});
// Borrow the complete topology in its owning representation. A ValueProgram
// includes any exception edges represented in its working blocks.
[[nodiscard]] DominatorResult BuildValueDominators(
    const ValueProgram&, BlockId entry = {}, DominatorBudget budget = {});
[[nodiscard]] DominatorResult BuildExceptionDominators(
    const ExceptionFlow&, BlockId entry = {}, DominatorBudget budget = {});
// The transposed graph adds a virtual exit after the last original block.
// Its predecessor traversal borrows the original successor rows.
[[nodiscard]] DominatorResult BuildNormalPostdominators(
    const NormalFlow&, DominatorBudget budget = {});
[[nodiscard]] DominatorResult BuildValuePostdominators(
    const ValueProgram&, DominatorBudget budget = {});
// General completion graphs use CSR adjacency without synthetic binary-fanout
// nodes. The same LT implementation and budgets apply to every supplied edge.
struct DominatorAdjacency {
  std::span<const std::uint32_t> offsets;
  std::span<const BlockId> successors;
};
[[nodiscard]] DominatorResult BuildDominators(
    DominatorAdjacency graph,BlockId entry = {},DominatorBudget budget = {});
// The caller already grouped typed (source, target) arcs by source.
[[nodiscard]] DominatorResult BuildGroupedArcDominators(
    std::span<const std::uint32_t> offsets, std::span<const std::pair<BlockId, BlockId>> arcs,
    BlockId entry = {}, DominatorBudget budget = {});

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
    DominatorAdjacency graph, const DominatorTree& tree, BlockId entry = {},
    DominatorBudget budget = {});
[[nodiscard]] std::variant<EdgeDominance, DominatorError> BuildValueEdgeDominance(
    const ValueProgram& graph, const DominatorTree& tree, BlockId entry = {}, DominatorBudget budget = {});
[[nodiscard]] std::variant<EdgeDominance, DominatorError> BuildExceptionEdgeDominance(
    const ExceptionFlow& graph, const DominatorTree& tree, BlockId entry = {}, DominatorBudget budget = {});
}  // namespace abcd::analysis
#endif
