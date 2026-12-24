// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstdio>

#include "abcd/graph/dominator_builder.h"
#include "abcd/graph/region_tree.h"

namespace {
using namespace abcd;
enum class Transfer { kFallthrough };
using Block = ir::BasicBlock<unsigned, Transfer>;
using Rows = std::array<unsigned, 4>;

// Independent vertex-deletion oracle. Exit is reachable only from a
// terminating block. A closed loop has no postdominators on this view.
unsigned Reach(const Rows& rows, unsigned from, unsigned omitted = 4) {
  unsigned seen = 1u << from;
  const unsigned allowed = ~(1u << omitted);
  seen &= allowed;
  for (unsigned round = 0; round < rows.size(); ++round)
    for (unsigned node = 0; node < rows.size(); ++node)
      if (seen & (1u << node)) seen |= rows[node] & allowed;
  return seen;
}

bool Matches(const graph::DominatorResult& result, const Rows& rows,
             unsigned entry, unsigned size) {
  auto* tree = std::get_if<graph::DominatorTree>(&result);
  if (!tree || tree->nodes.size() != size) return false;
  for (unsigned ancestor = 0; ancestor < size; ++ancestor) {
    const unsigned dominated =
        Reach(rows, entry) & ~Reach(rows, entry, ancestor);
    for (unsigned node = 0; node < size; ++node)
      if (tree->Dominates({ancestor}, {node}) != bool(dominated & (1u << node)))
        return false;
  }
  return true;
}

bool Check(unsigned code) {
  std::array<Block, 3> blocks{};
  const ir::ControlFlow<Block> view{blocks};
  Rows forward{}, reverse{};
  for (unsigned node = 0; node < blocks.size(); ++node, code /= 13) {
    auto& block = blocks[node];
    unsigned row = code % 13;
    if (!row) {
      reverse[3] |= 1u << node;
      continue;
    }
    block.successor_count = row <= 3 ? 1 : 2;
    row -= block.successor_count == 1 ? 1 : 4;
    for (unsigned edge = 0; edge < block.successor_count; ++edge, row /= 3) {
      const unsigned target = row % 3;
      const auto kind =
          edge ? ir::FlowEdgeKind::kFallthrough : ir::FlowEdgeKind::kTaken;
      block.successors[edge] = {{target}, kind};
      if (view.Edge({{node}, edge}).kind != kind) return false;
      forward[node] |= 1u << target;
      reverse[target] |= 1u << node;
    }
  }
  for (unsigned entry = 0; entry < blocks.size(); ++entry)
    if (!Matches(graph::DominatorBuilder(view, ir::BlockId{entry}).Build(),
                 forward, entry, 3))
      return false;
  const auto post = graph::BuildPostdominators(view);
  if (!Matches(post, reverse, 3, 4)) return false;
  const auto reachable = Reach(forward, 0);
  bool cycle = false;
  for (unsigned from = 0; from < 3; ++from)
    if (reachable & (1u << from))
      for (unsigned to = 0; to < 3; ++to)
        if ((forward[from] & (1u << to)) && (Reach(forward, to) & (1u << from)))
          cycle = true;
  if (cycle || reachable != 7) {
    const auto dom = graph::DominatorBuilder(view, ir::BlockId{}).Build();
    if (!graph::IndexForwardRegions(view, std::get<graph::DominatorTree>(dom),
                                    std::get<graph::DominatorTree>(post))
             .empty())
      return false;
  }
  return true;
}
// Enumerate ordered successor pairs (including duplicates), single arcs
// and sinks in every five-block forward projection. Removing a physical
// stop must disconnect every terminal. Removing its header must cut the
// stop off from the entry, independently of either immediate-parent tree.
bool CheckRegions(unsigned code) {
  std::array<Block, 5> blocks{};
  constexpr unsigned count = blocks.size();
  std::array<unsigned, count> edges{};
  unsigned sinks = 0;
  for (unsigned id = 0; id < count; ++id) {
    const unsigned choices = count - id - 1;
    const unsigned radix = 1 + choices + choices * choices;
    unsigned row = code % radix;
    code /= radix;
    if (row == 0) {
      sinks |= 1u << id;
      continue;
    }
    auto& block = blocks[id];
    block.successor_count = row <= choices ? 1 : 2;
    row -= block.successor_count == 1 ? 1 : choices + 1;
    for (unsigned e = 0; e < block.successor_count; ++e, row /= choices) {
      auto target = id + 1 + row % choices;
      block.successors[e].target = {target};
      edges[id] |= 1u << target;
    }
  }
  const auto reach = [&](unsigned start, unsigned omit = 5) {
    unsigned seen = 1u << start;
    for (unsigned i = start; i < count; ++i)
      if (i != omit && (seen & (1u << i))) seen |= edges[i];
    return seen & ~(1u << omit);
  };
  const ir::ControlFlow<Block> flow{blocks};
  const auto forward = graph::DominatorBuilder(flow, ir::BlockId{}).Build();
  const auto reverse = graph::BuildPostdominators(flow);
  const auto sites =
      graph::IndexForwardRegions(flow, std::get<graph::DominatorTree>(forward),
                                 std::get<graph::DominatorTree>(reverse));
  if (reach(0) != (1u << count) - 1) return sites.empty();
  if (sites.size() != count) return false;
  std::array<unsigned, count> owners;
  owners.fill(count);
  for (unsigned id = 0; id < count; ++id) {
    if (sites[id].enclosing != owners[id]) return false;
    unsigned stop = id + 1;
    while (stop < count && (reach(id, stop) & sinks)) ++stop;
    const bool distinct = edges[id] & (edges[id] - 1);
    const bool opens =
        distinct && stop < count && !(reach(0, id) & (1u << stop));
    if (sites[id].opens_region != opens) return false;
    if (opens) {
      const auto inside = reach(id, stop);
      for (unsigned j = id + 1; j < count; ++j)
        if (inside & (1u << j)) owners[j] = id;
    }
  }
  return true;
}

bool CheckBoundaries() {
  struct Parents {
    std::array<unsigned, 5> values;
    unsigned Parent(unsigned id) const { return values[id]; }
  };
  const Parents dom{{5, 0, 0, 0, 3}}, post{{3, 3, 3, 4, 5}};
  for (bool crossing : {false, true}) {
    std::array<graph::RegionSite, 5> sites{};
    graph::RegionTree regions(dom, post, sites);
    regions.Open(0, true);
    for (unsigned i = 0; i < sites.size(); ++i) regions.Attach(i);
    regions.ObserveArc(0, 1);
    regions.ObserveArc(0, 2);
    regions.ObserveArc(1, 3);
    regions.ObserveArc(2, 3);
    regions.ObserveArc(3, 4);
    regions.ObserveSite(2, false);
    if (regions.Join(0)) return false;
    if (crossing) regions.ObserveArc(1, 4);
    if (regions.Seal() == crossing || regions.LinearJoin(0)) return false;
    if ((regions.Join(0) == 3) == crossing) return false;
  }
  return true;
}
}  // namespace

int main() {
  if (!CheckBoundaries()) return 2;
  for (unsigned code = 0; code < 21 * 13 * 7 * 3; ++code)
    if (!CheckRegions(code)) {
      std::fprintf(stderr, "region mismatch for graph %u\n", code);
      return 3;
    }
  // Empty, three single and nine ordered pairs of successors per row.
  for (unsigned code = 0; code < 13 * 13 * 13; ++code)
    if (!Check(code)) {
      std::fprintf(stderr, "dominance mismatch for graph %u\n", code);
      return 1;
    }
}
