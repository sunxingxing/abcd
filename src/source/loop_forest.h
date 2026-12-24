// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_LOOP_FOREST_H_
#define ABCD_SOURCE_LOOP_FOREST_H_

#include "control_view.h"

namespace abcd::graph { struct DominatorTree; }
namespace abcd::analysis { using graph::DominatorTree; }

namespace abcd::source {
struct LoopId { std::uint32_t value; auto operator<=>(const LoopId&) const = default; };
struct NaturalLoop {
  ControlNodeId header;
  std::optional<LoopId> parent;
  // Original header dominance, retained when lexical ownership is extended.
  std::uint32_t dominance_begin = 0, dominance_end = 0;
};
struct LoopForest {
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  ControlViewKind view = ControlViewKind::kNormal;
  std::vector<NaturalLoop> loops;
  // Innermost owner only. Never replicate blocks in every enclosing loop.
  std::vector<std::optional<LoopId>> owners;
  // Indexed by this view's ControlArcId; parallel alternatives stay distinct.
  std::vector<std::optional<LoopId>> backedges;
  // Topological order with precisely the dominance backedges removed.
  std::vector<ControlNodeId> forward_order;
};
// Only the verified, unprojected entry-zero view can borrow. Borrowed
// fields expire together at ReleaseFlow or method exit. Local callers
// retain ownership and may move out the columns they need.
struct LoopDiscovery {
  LoopForest local;
  const LoopForest* shared = nullptr;
  const analysis::DominatorTree* shared_dominance = nullptr;
  const LoopForest& Forest() const { return shared ? *shared : local; }
};
enum class LoopError : std::uint8_t {
  kInvalidGraph, kUnreachable, kIrreducible, kResourceLimit, kWorkLimit
};
[[nodiscard]] std::variant<LoopDiscovery, LoopError> DiscoverControlLoops(
    ControlGraphView graph, std::span<const ControlNodeId> entries,
    analysis::DominatorTree* standalone_dominance = nullptr);
// Normal-CFG candidate discovery, not executable-source certification. Uses
// existing Lengauer-Tarjan dominance and compressed reverse loop discovery;
// final region/edge/AST checks must still prove each break/continue placement.
// No dependency on block numbering, PCs, or bytecode fallthrough adjacency.
[[nodiscard]] std::variant<LoopForest, LoopError> BuildLoopForest(
    const analysis::ValueProgram& graph);
// Multiple roots represent independently entered projected body/handler
// regions. Synthetic dominance roots never appear in the returned forest.
// A requested dominance tree has the same roots and graph, and is moved out
// only on success. Its node storage is separate from the forest's allocation.
[[nodiscard]] std::variant<LoopForest, LoopError> BuildLoopForest(
    ControlGraphView graph, std::span<const ControlNodeId> entries, analysis::DominatorTree* dominance = nullptr);
// Discover loop membership over original normal arcs. The caller supplies the
// entry-zero dominance of the same graph with the same node IDs. For a phased
// view this must include exceptional edges. A handler reached inside a loop
// is part of its execution. Entry from outside can invalidate a backedge.
[[nodiscard]] std::variant<LoopForest, LoopError> BuildLoopForestWithExecutionDominance(
    ControlGraphView normal, const analysis::DominatorTree& execution_dominance);
}  // namespace abcd::source
#endif
