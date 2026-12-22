// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FORWARD_CONTROL_H_
#define ABCD_SOURCE_FORWARD_CONTROL_H_
#include "forward_layout.h"
namespace abcd::source {
struct ForwardValueRegions;
struct ForwardRegion {
  ControlId wrapper,body;
  // Absent for each component's outer normal-completion boundary.
  std::optional<analysis::WorkBlockId> target;
  // Only an original executable block can supply a declaration prefix.
  std::optional<analysis::WorkBlockId> prefix;
  bool operator==(const ForwardRegion&) const = default;
};
struct ForwardRegions {
  ForwardLayout layout;
  std::vector<ForwardComponent> components;
  std::vector<ControlId> entries;
  std::vector<ForwardRegion> regions;
  // First component outer scope; the normal single-entry adapter uses it.
  ForwardScopeId outer;
  // In normal flow, a single-entry value region can be kept structured inside
  // the forward layout. Its projected layout and original-edge bindings are
  // checked before any selection owns these original nodes.
  std::shared_ptr<const ForwardValueRegions> value_regions;
  // Reconstruct the natural loop forest without optional exit-corridor
  // extension. Every additional landing still needs a checked transfer.
  bool natural_loop_boundaries = false;
};
// A verified value region or direct decision can supply a real guard
// body. Unstructured forward branches still lead to transfer ports.
// Actual operand eligibility and edge ownership are checked per use.
inline bool SupportsGuardChains(const ControlPlan& plan) {
  return !plan.switches && plan.loops.empty() && plan.forwarding.empty() &&
      (!plan.forward_regions || plan.forward_regions->value_regions ||
       !plan.forward_regions->layout.decisions.empty() || !plan.forward_regions->layout.guards.empty());
}

// The plan remains qualified by the borrowed view. Projected block/arc
// indices must be mapped by its owner before normal-source publication.
[[nodiscard]] ControlPlan BuildForwardControlView(ControlGraphView graph,
    std::span<const ControlNodeId> entries,std::span<const NestedForwardTransfer> transfers = {},
    std::optional<ForwardCaptureScopeDemand> scope = {}, ForwardOrderGroups groups = {},
    std::span<const std::uint8_t> pinned = {});
void VerifyForwardControlView(ControlGraphView graph,std::span<const ControlNodeId> entries,
    const ControlPlan& plan,std::span<const NestedForwardTransfer> transfers = {});
[[nodiscard]] ControlPlan BuildLoopForwardControl(const analysis::ValueProgram& graph,
    std::span<const ControlScopeDemand> scopes = {});
void VerifyLoopForwardControl(const analysis::ValueProgram& graph,const ControlPlan& plan);
// Normal single-entry DAG only. Does not alter original blocks, operations,
// edges or phi inputs. Source/flow consumers independently verify this plan.
[[nodiscard]] ControlPlan BuildForwardControl(const analysis::ValueProgram& graph,
    std::span<const ControlScopeDemand> scopes = {});
void VerifyForwardControl(const analysis::ValueProgram& graph,const ControlPlan& plan);
}
#endif
