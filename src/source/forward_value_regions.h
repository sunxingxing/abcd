// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FORWARD_VALUE_REGIONS_H_
#define ABCD_SOURCE_FORWARD_VALUE_REGIONS_H_

#include "forward_control.h"

namespace abcd::source {
// Keep closed value regions structured inside a lexical forward layout.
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
[[nodiscard]] ControlPlan BuildScopedForwardControl(ControlGraphView graph,
    std::span<const ControlNodeId> entries, std::span<const NestedForwardTransfer> transfers,
    ControlQuota& quota);
[[nodiscard]] ControlPlan BuildScopedForwardControl(ControlGraphView graph,
    std::span<const ControlNodeId> entries, std::span<const NestedForwardTransfer> transfers,
    ControlQuota& quota, std::optional<std::span<const analysis::ValueDefinition>> normal_values,
    std::optional<ForwardCaptureScopeDemand> scope = {},
    std::span<const analysis::ValueDefinition> phased_values = {});
void VerifyScopedForwardControl(ControlGraphView graph, std::span<const ControlNodeId> entries,
    std::span<const NestedForwardTransfer> transfers, const ControlPlan& plan, ControlQuota& quota);
[[nodiscard]] std::optional<ControlPlan> BuildForwardValueRegions(
    const analysis::ValueProgram& graph, ControlQuota& quota);
void VerifyForwardValueRegions(const analysis::ValueProgram& graph,
    const ControlPlan& plan, ControlQuota& quota);
}  // namespace abcd::source
#endif
