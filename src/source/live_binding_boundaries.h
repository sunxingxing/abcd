// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_LIVE_BINDING_BOUNDARIES_H_
#define ABCD_SOURCE_LIVE_BINDING_BOUNDARIES_H_

#include "flow_constants.h"
#include "flow_definitions.h"

namespace abcd::source {
// Only the all-read projection may supply these facts. Entry demand, reset
// and unavailable transfer prevent a proof based solely on local definitions.
// Stable entry values and competing definitions remain solver-specific.
struct LiveBindingBoundaries {
  const RecoveryFlow& flow;
  const FlowLiveness& live;
  std::vector<std::uint8_t> external;
};

[[nodiscard]] LiveBindingBoundaries CollectLiveBindingBoundaries(
    const RecoveryFlow&, const FlowLiveness&);
[[nodiscard]] std::variant<FlowReadCoverage, TreeStructureError> AnalyzeFlowReadCoverage(
    const LiveBindingBoundaries&);
[[nodiscard]] std::variant<FlowConstants, TreeStructureError> AnalyzeFlowConstants(
    const LiveBindingBoundaries&, std::span<const FlowDefinitionValue>, FlowValueEquations,
    std::span<const TreeLiteral>, std::span<const std::u16string>);
}  // namespace abcd::source
#endif
