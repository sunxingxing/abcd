// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_BLOCK_ORDER_H_
#define ABCD_ANALYSIS_BLOCK_ORDER_H_

#include "abcd/analysis/normal_flow.h"

namespace abcd::analysis {
struct BlockOrder {
  std::vector<BlockId> blocks;
  std::size_t unreachable = 0;
};
enum class OrderError {
  kEmptyGraph,
  kInvalidEntry,
  kInvalidEdge,
  kResumeEdge,
  kCycle,
  kResourceLimit
};

// Kahn ordering of the entry-reachable normal graph. All edges, including
// unreachable ones, are validated; resume edges require a different activation
// model and are rejected. O(B+E) time, O(B) storage, no recursion.
// Missing exceptional edges are NOT inferred: unreachable here does not
// mean dead in the program. This is analysis order, NOT a permitted reordering
// of instructions or permission to discard blocks from recovered source.
[[nodiscard]] std::variant<BlockOrder, OrderError> OrderAcyclicBlocks(
    const NormalFlow& graph, BlockId entry = {});
// Same validation/bounds, but orders the quotient after removing self edges.
// A reachable cycle involving distinct blocks is still rejected. The original
// self edges remain executable; consumers must model their repeated effects.
[[nodiscard]] std::variant<BlockOrder, OrderError> OrderBlockLoops(
    const NormalFlow& graph, BlockId entry = {});
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_BLOCK_ORDER_H_
