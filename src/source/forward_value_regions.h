// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FORWARD_VALUE_REGIONS_H_
#define ABCD_SOURCE_FORWARD_VALUE_REGIONS_H_

#include "forward_control.h"

namespace abcd::source {
// Keep closed statement and value regions structured inside a lexical forward layout.
struct ForwardValueRegion {
  // Entry first and continuation last. The continuation belongs to the
  // enclosing layout, even if it is itself another value region's entry.
  std::vector<ControlNodeId> blocks;
  ControlPlan control;
};
struct ForwardValueAnchor {
  ControlNodeId prefix;
  std::optional<ControlNodeId> target;
};
[[nodiscard]] ForwardValueAnchor ValueRegionAnchor(const ForwardRegions&, ForwardScopeId);
[[nodiscard]] std::span<const ForwardValueRegion> LocalForwardValueRegions(const ForwardRegions&);
// All IDs belong to this invocation's view. Normal loop projections
// retain the original block prefix. Only phased views use phase IDs.
struct ForwardRegionInput {
  // Borrow the exact owner of the normal block prefix, including its
  // edge-qualified Phi inputs. Never interpret phase IDs in this domain.
  const analysis::ValueProgram* normal_program = nullptr;
  std::span<const analysis::ValueDefinition> phased_values = {};
  std::span<const ControlScopeDemand> scopes = {};
  std::optional<ForwardCaptureScopeDemand> capture = {};
  ForwardOrderGroups groups = {};
};
[[nodiscard]] ControlPlan BuildScopedForwardControl(ControlGraphView graph,
    std::span<const ControlNodeId> entries, std::span<const NestedForwardTransfer> transfers,
    const ForwardRegionInput& input = {});
void VerifyScopedForwardControl(ControlGraphView graph, std::span<const ControlNodeId> entries,
    std::span<const NestedForwardTransfer> transfers, const ControlPlan& plan);
void VerifyForwardValueRegions(const analysis::ValueProgram& graph,
    const ControlPlan& plan);
}  // namespace abcd::source
#endif
