// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_DOMINATOR_BUILDER_H_
#define ABCD_ANALYSIS_DOMINATOR_BUILDER_H_

#include "abcd/analysis/dominators.h"
#include "../phase_arena.h"

#include "abcd/graph/dominator_builder.h"

namespace abcd::analysis::detail {
using graph::kAbsent;
using graph::IndexDominatorPredecessors;
using graph::TransposedDominatorAdjacency;

template<class Adjacency>
class DominatorBuilder : public graph::DominatorBuilder<Adjacency, PhaseArena> {
 public:
  DominatorBuilder(Adjacency graph, BlockId entry)
      : abcd::graph::DominatorBuilder<Adjacency, PhaseArena>(graph, entry) {}
};

template<class Adjacency>
DominatorResult BuildPostdominators(Adjacency graph) {
  return abcd::graph::BuildPostdominators<PhaseArena>(graph);
}
}  // namespace abcd::analysis::detail
#endif
