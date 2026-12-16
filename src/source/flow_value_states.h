// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_VALUE_STATES_H_
#define ABCD_SOURCE_FLOW_VALUE_STATES_H_
#include "flow_liveness.h"
#include "binding_actions.h"
namespace abcd::source {
class FlowReachability;
// Sparse evaluation states, not storage liveness. A forwarding state keeps
// its own last completion guard; its source skips only unchanged unit/value
// transport. Joins, successful writes and callback clobbers remain explicit.
struct FlowValueStates {
  const FunctionTree* tree=nullptr;
  const FlowEffectInput* completion=nullptr;
  const RecoveryFlow* owner=nullptr;
  FlowTopologyStamp topology{};
  std::vector<LiveBinding> states;
  // Canonical source point for the same binding. A self entry keeps the
  // original state, so no optional tag or repeated binding is needed.
  std::vector<FlowPoint> canonical;
  std::vector<std::uint8_t> reachable;
};
[[nodiscard]] std::variant<FlowValueStates,TreeStructureError> BuildFlowValueStates(
    const RecoveryFlow&, FlowReachability* = nullptr, const FunctionTree* = nullptr, const FlowEffectInput* = nullptr,
    std::optional<BindingActions>* retain_actions = nullptr);
}
#endif
