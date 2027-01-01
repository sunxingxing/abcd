// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <concepts>
#include <functional>
#include <limits>
#include <memory_resource>
#include <optional>
#include <queue>
#include <utility>
#include <vector>

#include "abcd/graph/value_dependents.h"

namespace abcd::graph {
// Maximum over paths of their minimum edge capacity. An unreachable node
// differs from a reachable node of capacity zero. The caller owns the
// immutable adjacency and supplies a capacity projection for this solve.
template <std::unsigned_integral Capacity, class Edge, class Offset, OccurrenceOrder Order,
          class Project>
std::pmr::vector<std::optional<Capacity>> WidestPaths(
    const ValueDependents<Edge, Offset, Order>& graph, Offset root, Project capacity,
    std::pmr::memory_resource& memory) {
  using Item = std::pair<Capacity, Offset>;
  std::pmr::vector<std::optional<Capacity>> best(graph.Size(), &memory);
  std::priority_queue<Item, std::pmr::vector<Item>> pending{
      std::less<Item>{}, std::pmr::vector<Item>(&memory)};
  best.at(root) = std::numeric_limits<Capacity>::max();
  pending.emplace(*best[root], root);
  while (!pending.empty()) {
    const auto [limit, source] = pending.top();
    pending.pop();
    if (limit != best[source]) continue;
    // No pending path can improve this source, even around a cycle.
    for (const auto& edge : graph.Users(source)) {
      const auto next = std::min<Capacity>(limit, capacity(edge));
      auto& current = best.at(edge.target);
      if (current && *current >= next) continue;
      current = next;
      pending.emplace(next, edge.target);
    }
  }
  return best;
}
}  // namespace abcd::graph
