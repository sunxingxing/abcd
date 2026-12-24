// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/ir/control_flow.h"
#include <optional>
#include <variant>
#include <vector>

namespace abcd::graph {
using ir::BlockId;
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
using DominatorResult = std::variant<DominatorTree, DominatorError>;

// General completion graphs use CSR adjacency without synthetic binary-fanout nodes.
struct DominatorAdjacency {
  std::span<const std::uint32_t> offsets;
  std::span<const BlockId> successors;
};
inline bool DominatorTree::Dominates(BlockId ancestor, BlockId descendant) const {
  if (ancestor.value >= nodes.size() || descendant.value >= nodes.size())
    return false;
  const auto& a = nodes[ancestor.value];
  const auto& b = nodes[descendant.value];
  return a.begin != 0 && b.begin != 0 && a.begin <= b.begin && b.begin < a.end;
}

}  // namespace abcd::graph
