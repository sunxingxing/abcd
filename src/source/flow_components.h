// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_SOURCE_FLOW_COMPONENTS_H_
#define ABCD_SOURCE_FLOW_COMPONENTS_H_

#include "../phase_arena.h"
#include "abcd/graph/dense_components.h"

namespace abcd::source {
template<class Adjacency, class Visit>
void VisitFlowComponents(const Adjacency& graph, Visit visit) {
  PhaseArena memory;
  abcd::graph::VisitDenseComponents(graph, memory, visit);
}
}  // namespace abcd::source
#endif
