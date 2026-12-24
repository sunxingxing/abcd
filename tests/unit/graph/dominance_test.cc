// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstdio>

#include "abcd/graph/dominator_builder.h"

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
  return Matches(graph::BuildPostdominators(view), reverse, 3, 4);
}
}  // namespace

int main() {
  // Empty, three single and nine ordered pairs of successors per row.
  for (unsigned code = 0; code < 13 * 13 * 13; ++code)
    if (!Check(code)) {
      std::fprintf(stderr, "dominance mismatch for graph %u\n", code);
      return 1;
    }
}
