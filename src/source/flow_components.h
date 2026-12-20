// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_SOURCE_FLOW_COMPONENTS_H_
#define ABCD_SOURCE_FLOW_COMPONENTS_H_

#include "../phase_arena.h"
#include <algorithm>
#include <cstdint>
#include <limits>
#include <span>
#include <type_traits>
#include <vector>

namespace abcd::source {
// Iterative Tarjan on validated adjacency. Members are borrowed only for
// this callback. Sink components are emitted before their predecessors.
template<class Adjacency, class Visit>
void VisitFlowComponents(const Adjacency& graph, Visit visit) {
  constexpr auto kAbsent = std::numeric_limits<std::uint32_t>::max();
  using Members = std::span<const std::uint32_t>;
  constexpr bool report_cycles = std::is_invocable_v<Visit&, Members, bool>;
  // An absent index means undiscovered. After discovery an absent low
  // link means the vertex has left the active stack. No valid DFS index
  // reaches the sentinel, even with UINT32_MAX vertices.
  struct Links { std::uint32_t index = UINT32_MAX, low = UINT32_MAX; };
  struct CycleLinks : Links { bool self = false; };
  using Node = std::conditional_t<report_cycles, CycleLinks, Links>;
  // A physical SSA input table can have more rows than value IDs.
  // Keep the native cursor width while compact graphs retain 32-bit frames.
  using Edge = decltype(graph.First(std::uint32_t{}));
  constexpr auto kNoEdge = std::numeric_limits<Edge>::max();
  struct Frame { std::uint32_t node; Edge edge; };
  PhaseArena memory;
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
    push(root);
    while (!search.empty()) {
      auto& frame = search.back();
      auto& node = nodes[frame.node];
      if (frame.edge != kNoEdge) {
        const auto target = graph.Target(frame.node, frame.edge);
        frame.edge = graph.Next(frame.node, frame.edge);
        if constexpr (report_cycles) node.self |= target == frame.node;
        const auto& other = nodes[target];
        if (other.index == kAbsent) push(target);
        else if (other.low != kAbsent) node.low = std::min(node.low, other.index);
        continue;
      }
      if (node.low == node.index) {
        auto pending = active.size();
        std::uint32_t member;
        do {
          member = active[--pending];
          nodes[member].low = kAbsent;
        } while (member != frame.node);
        const auto members = Members(active).subspan(pending);
        if constexpr (report_cycles) visit(members, node.self || members.size() > 1);
        else visit(members);
        active.resize(pending);
      }
      search.pop_back();
      if (!search.empty()) {
        auto& parent = nodes[search.back().node];
        // A completed child is a separate component and cannot lower
        // its parent's low link. Its retired sentinel is neutral for min.
        parent.low = std::min(parent.low, node.low);
      }
    }
  }
}
}  // namespace abcd::source
#endif
