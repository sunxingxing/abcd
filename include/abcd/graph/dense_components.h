// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <span>
#include <type_traits>
#include <vector>

#include "abcd/graph/strong_components.h"

namespace abcd::graph {
// Iterative Tarjan on validated adjacency. Members are borrowed only for
// this callback. Sink components are emitted before their predecessors.
template <class Adjacency, class Visit>
void VisitDenseComponents(const Adjacency& graph,
                          std::pmr::memory_resource& memory, Visit&& visit) {
  constexpr auto kAbsent = std::numeric_limits<std::uint32_t>::max();
  using Members = std::span<const std::uint32_t>;
  constexpr bool report_cycles = std::is_invocable_v<Visit&, Members, bool>;
  // An absent index means undiscovered. After discovery an absent low
  // link means the vertex has left the active stack. No valid DFS index
  // reaches the sentinel, even with UINT32_MAX vertices.
  struct Links {
    std::uint32_t index = UINT32_MAX, low = UINT32_MAX;
  };
  struct CycleLinks : Links {
    bool self = false;
  };
  using Node = std::conditional_t<report_cycles, CycleLinks, Links>;
  // A physical SSA input table can have more rows than value IDs.
  // Keep the native cursor width while compact graphs retain 32-bit frames.
  using Edge = decltype(graph.First(std::uint32_t{}));
  constexpr auto kNoEdge = std::numeric_limits<Edge>::max();
  struct Frame {
    std::uint32_t node;
    Edge edge;
  };
  std::pmr::vector<Node> nodes(&memory);
  std::pmr::vector<Frame> search(&memory);
  std::pmr::vector<std::uint32_t> active(&memory);
  const auto count = graph.Size();
  nodes.resize(count);
  // Only discovery indices need sentinels. Keep both stacks contiguous
  // without writing unused frames or clearing every slot before its push.
  search.reserve(count);
  active.reserve(count);
  std::uint32_t next_index = 0;
  const auto push = [&](std::uint32_t node) {
    nodes[node].index = nodes[node].low = next_index;
    ++next_index;
    search.push_back({node, graph.First(node)});
    active.push_back(node);
  };
  for (std::uint32_t root = 0; root < count; ++root) {
    if (nodes[root].index != kAbsent) continue;
    if constexpr (requires { graph.Includes(root); })
      if (!graph.Includes(root)) continue;
    push(root);
    using Step = ComponentStep<std::uint32_t>;
    const auto advance = [&](std::uint32_t id) -> Step {
      auto& frame = search.back();
      while (frame.edge != kNoEdge) {
        const auto target = graph.Target(id, frame.edge);
        frame.edge = graph.Next(id, frame.edge);
        if constexpr (requires { graph.Includes(target); })
          if (target == kAbsent || !graph.Includes(target)) continue;
        if constexpr (report_cycles) nodes[id].self |= target == id;
        const auto& other = nodes[target];
        if (other.index == kAbsent) {
          push(target);
          return {Step::kChild, target};
        }
        if (other.low != kAbsent) return {Step::kActive, other.index};
      }
      return {Step::kEnd};
    };
    const auto finish = [&](std::uint32_t id, bool closes,
                            std::uint32_t& parent) {
      if (closes) {
        auto pending = active.size();
        std::uint32_t member;
        do {
          member = active[--pending];
          nodes[member].low = kAbsent;
        } while (member != id);
        const auto members = Members(active).subspan(pending);
        if constexpr (report_cycles)
          visit(members, nodes[id].self || members.size() > 1);
        else
          visit(members);
        active.resize(pending);
      }
      search.pop_back();
      if (!search.empty()) parent = search.back().node;
      return true;
    };
    (void)VisitComponentTree(
        root, advance, [&](auto id) { return nodes[id].index; },
        [&](auto id) -> auto& { return nodes[id].low; }, finish);
  }
}
}  // namespace abcd::graph
