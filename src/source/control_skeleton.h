// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CONTROL_SKELETON_H_
#define ABCD_SOURCE_CONTROL_SKELETON_H_

#include "control_plan.h"
#include "abcd/analysis/dominators.h"

namespace abcd::source {
struct ForwardOrderGroupIndex;
struct ScopedControlEntry {
  ControlNodeId node;
  std::optional<LoopId> scope;
  // Continuing arms use normal wrapper ports. Ordinary return/throw ends locally.
  // Protocol projections still require independent exhaustion evidence.
  bool normal_ports_only = false;
};
struct IteratorLoopEntry {
  ControlNodeId acquisition, header;
};
struct IteratorBodyScope {
  ControlNodeId node, header;
  auto operator<=>(const IteratorBodyScope&) const = default;
};
// Lexical composition of already discovered natural loops. A contained region
// can enter inside an enclosing loop without being a new dominance root there.
struct LoopExitBoundary { ControlNodeId header, allocation; };
struct ControlLoopLayout {
  std::vector<NaturalLoop> loops;
  std::vector<std::optional<LoopId>> owners;
  // Original projected phase IDs, ordered by acquisition. Loop reparenting
  // changes LoopIds but leaves this protocol association valid.
  std::vector<IteratorLoopEntry> iterator_entries;
  // Projected ordinary body membership or a sealed native return action.
  std::vector<IteratorBodyScope> iterator_body_scopes;
  // Keep the discovery tree only when this projection preserves its nodes,
  // roots and ordinary arcs. A summary or rerouted port can change dominance.
  analysis::DominatorTree dominance;
  // Only during normal entry-zero exit resolution inside the method.
  const analysis::DominatorTree* shared_dominance = nullptr;
  const analysis::DominatorTree& Dominance() const {
    return shared_dominance ? *shared_dominance : dominance;
  }
  // Only ordinary exception projection accounts for every exit by CFG
  // edges and scoped try entries. Protocol projections need native ports.
  bool ordinary_exception_projection = false;
  // A preserving completion belongs outside loops entered by RETURN
  // cleanup, but can remain inside a loop containing the suspension.
  struct YieldExit { ControlNodeId terminal, suspension; };
  std::vector<YieldExit> yield_exits = {};
  // Only the protocol owner can prove that every native loop header
  // has a mapped exhaustion. Partial constraints cannot identify ordinary loops.
  bool complete_iterator_exhaustions = false;
  // Keep the same physical boundary during discovery and exit convergence.
  std::optional<LoopExitBoundary> boundary = {};
};
enum class ControlFallback : std::uint8_t { kNone, kForward };
// A nested exit orders its continuation at the enclosing statement. The
// concrete transfer still originates in the nested statement's component.
struct NestedForwardExit {
  ControlNodeId anchor, target;
};
struct NestedForwardTransfer {
  ControlNodeId source;
  NestedForwardExit exit;
  // Synthetic terminal introduced on an original edge. Its projected node
  // is the transfer itself. Real terminal blocks keep their operations.
  bool replaces_port = false;
};
struct LoopExitConstraint {
  ControlNodeId header, source;
  analysis::FlowEdgeKind kind;
};
struct EnclosingLoopExit {
  // Apply while the source retains this owner. No exit owner means the
  // original arc continues an enclosing header.
  LoopId source;
  std::optional<LoopId> owner;
};
// Remap only loop IDs after composing parents. Headers and original arcs are
// invariant, and callers use the map for any scopes held outside the layout.
[[nodiscard]] std::vector<LoopId> OrderLoopParents(ControlLoopLayout& layout);
// Extend lexical ownership through exit arms, inner loops first. Internal
// joins require unanimous incoming ownership; external joins/roots stop it.
// An enclosing-exit projection enables a shared continuation to be derived
// from the remaining destinations. Natural loops and original arcs stay intact.
void ExtendLoopExitCorridors(ControlGraphView graph, std::span<const ControlNodeId> entries,
    ControlLoopLayout& loops, std::span<const LoopExitConstraint> constraints = {},
    std::span<const std::optional<EnclosingLoopExit>> enclosing_exits = {},
    std::vector<std::optional<LoopId>>* narrower_owners = nullptr,
    std::optional<ControlNodeId> required_loop = {}, std::span<const ControlScopeDemand> scopes = {});
[[nodiscard]] ControlPlan BuildControlSkeleton(const analysis::ValueProgram& graph,
    std::span<const ControlId> entries);
[[nodiscard]] ControlPlan BuildControlSkeleton(ControlGraphView graph,
    std::span<const ControlId> entries, std::span<const ControlScopeDemand> scopes = {});
// Independent edge/ownership proof for an acyclic forest. Does not rediscover
// regions or postdominators, and does not certify the caller's projection.
void VerifyControlSkeleton(ControlGraphView graph, std::span<const ControlId> entries,
    const ControlPlan& plan);
[[nodiscard]] ControlPlan BuildLoopControl(const analysis::ValueProgram& graph, std::span<const ControlScopeDemand> scopes = {});
[[nodiscard]] ControlPlan BuildLoopControl(ControlGraphView graph,
    std::span<const ControlNodeId> entries, std::span<const ControlScopeDemand> scopes = {});
[[nodiscard]] ControlPlan BuildLoopControl(ControlGraphView graph,
    std::span<const ScopedControlEntry> entries, ControlLoopLayout loops, ControlFallback fallback = ControlFallback::kNone,
    std::span<const NestedForwardTransfer> transfers = {},
    std::span<const LoopExitConstraint> constraints = {},
    std::optional<ForwardCaptureScopeDemand> capture = {}, ForwardOrderGroupIndex* groups = nullptr);
void VerifyScopedLoopControl(ControlGraphView graph, std::span<const ScopedControlEntry> entries,
    ControlLoopLayout loops, const ControlPlan& plan, std::span<const LoopExitConstraint> constraints = {});
void VerifyLoopForwardControl(ControlGraphView graph, std::span<const ScopedControlEntry> entries,
    ControlLoopLayout loops, const ControlPlan& plan, std::span<const NestedForwardTransfer> transfers = {},
    std::span<const LoopExitConstraint> constraints = {});
void VerifyControlRegions(ControlGraphView graph, std::span<const ControlNodeId> entries,
    const ControlPlan& plan);
void VerifyControlRegions(ControlGraphView graph, std::span<const ScopedControlEntry> entries,
    const ControlPlan& plan);
}  // namespace abcd::source
#endif
