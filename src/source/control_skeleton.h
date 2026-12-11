// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CONTROL_SKELETON_H_
#define ABCD_SOURCE_CONTROL_SKELETON_H_

#include "control_plan.h"

namespace abcd::source {
struct ScopedControlEntry {
  ControlNodeId node;
  std::optional<LoopId> scope;
};
struct IteratorLoopEntry {
  ControlNodeId acquisition, header;
};
// Lexical composition of already discovered natural loops. A contained region
// can enter inside an enclosing loop without being a new dominance root there.
struct ControlLoopLayout {
  std::vector<NaturalLoop> loops;
  std::vector<std::optional<LoopId>> owners;
  // Original projected phase IDs, ordered by acquisition. Loop reparenting
  // changes LoopIds but leaves this protocol association valid.
  std::vector<IteratorLoopEntry> iterator_entries;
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
// Shared invocation budget, including failed acyclic attempts. A skeleton is a
// candidate; only final verification against the original CFG certifies it.
class ControlQuota {
 public:
  explicit ControlQuota(analysis::SemanticBudget budget) : remaining_(budget) {}
  void Work(std::uint64_t count = 1) {
    if (count > remaining_.work) throw ControlError::kWorkLimit;
    remaining_.work -= count;
  }
  void Admit(std::size_t count, std::size_t width) {
    if (count > remaining_.bytes / width) throw ControlError::kResourceLimit;
    remaining_.bytes -= count * width;
  }
  template <class T> void Size(std::vector<T>& values, std::size_t count) {
    Admit(count, sizeof(T)); Work(count); values.resize(count);
    Admit(values.capacity() - count, sizeof(T));
  }
  std::uint64_t RemainingWork() const { return remaining_.work; }
  analysis::SemanticBudget Remaining() const { return remaining_; }
 private:
  analysis::SemanticBudget remaining_;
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
[[nodiscard]] std::vector<LoopId> OrderLoopParents(ControlLoopLayout& layout, ControlQuota& quota);
// Extend lexical ownership through exit arms, inner loops first. Internal
// joins require unanimous incoming ownership; external joins/roots stop it.
// An enclosing-exit projection enables a shared continuation to be derived
// from the remaining destinations. Natural loops and original arcs stay intact.
void ExtendLoopExitCorridors(ControlGraphView graph, std::span<const ControlNodeId> entries,
    ControlLoopLayout& loops, ControlQuota& quota,
    std::span<const LoopExitConstraint> constraints = {},
    std::span<const std::optional<EnclosingLoopExit>> enclosing_exits = {},
    std::vector<std::optional<LoopId>>* narrower_owners = nullptr,
    std::optional<ControlNodeId> required_loop = {});
[[nodiscard]] ControlPlan BuildControlSkeleton(const analysis::ValueProgram& graph,
    std::span<const ControlId> entries, ControlQuota& quota);
[[nodiscard]] ControlPlan BuildControlSkeleton(ControlGraphView graph,
    std::span<const ControlId> entries, ControlQuota& quota,
    std::span<const ControlScopeDemand> scopes = {});
// Independent edge/ownership proof for an acyclic forest. Does not rediscover
// regions or postdominators, and does not certify the caller's projection.
void VerifyControlSkeleton(ControlGraphView graph, std::span<const ControlId> entries,
    const ControlPlan& plan, ControlQuota& quota);
[[nodiscard]] ControlPlan BuildLoopControl(const analysis::ValueProgram& graph, ControlQuota& quota,
    std::span<const ControlScopeDemand> scopes = {});
[[nodiscard]] ControlPlan BuildLoopControl(ControlGraphView graph,
    std::span<const ControlNodeId> entries, ControlQuota& quota,
    std::span<const ControlScopeDemand> scopes = {});
[[nodiscard]] ControlPlan BuildLoopControl(ControlGraphView graph,
    std::span<const ScopedControlEntry> entries, ControlLoopLayout loops, ControlQuota& quota,
    ControlFallback fallback = ControlFallback::kNone,
    std::span<const NestedForwardTransfer> transfers = {},
    std::span<const LoopExitConstraint> constraints = {});
void VerifyScopedLoopControl(ControlGraphView graph, std::span<const ScopedControlEntry> entries,
    ControlLoopLayout loops, const ControlPlan& plan, ControlQuota& quota,
    std::span<const LoopExitConstraint> constraints = {});
void VerifyLoopForwardControl(ControlGraphView graph, std::span<const ScopedControlEntry> entries,
    ControlLoopLayout loops, const ControlPlan& plan, ControlQuota& quota,
    std::span<const NestedForwardTransfer> transfers = {},
    std::span<const LoopExitConstraint> constraints = {});
void VerifyControlRegions(ControlGraphView graph, std::span<const ControlNodeId> entries,
    const ControlPlan& plan, ControlQuota& quota);
void VerifyControlRegions(ControlGraphView graph, std::span<const ScopedControlEntry> entries,
    const ControlPlan& plan, ControlQuota& quota);
}  // namespace abcd::source
#endif
