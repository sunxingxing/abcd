// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_VALUE_STATES_H_
#define ABCD_SOURCE_FLOW_VALUE_STATES_H_
#include "flow_liveness.h"
#include "binding_paths.h"
namespace abcd::source {
class FlowReachability;
// The kind solver requires a unique binding per write event. General value
// states allow multiple bindings, so defer rejection to that consumer.
class FlowWrites {
 public:
  void Observe(const FlowReference&, std::size_t events);
  bool SupportsKindSolver() const { return unique_; }
  bool Contains(FlowPoint point, SymbolId binding) const {
    return point.value < writes_.size() && writes_[point.value] == binding;
  }
 private:
  bool unique_ = true;
  std::vector<FlowOptionalId<SymbolId>> writes_;
};
// Sparse evaluation states, not storage liveness. A forwarding state keeps
// its own last completion guard; its source skips only unchanged unit/value
// transport. Joins, successful writes and callback clobbers remain explicit.
struct FlowValueStates {
  const FunctionTree* tree=nullptr;
  const FlowEffectInput* completion=nullptr;
  const RecoveryFlow* owner=nullptr;
  FlowTopologyStamp topology{};
  FlowWrites writes;
  std::vector<LiveBinding> states;
  // Canonical source point for the same binding. A self entry keeps the
  // original state, so no optional tag or repeated binding is needed.
  std::vector<FlowPoint> canonical;
  // A projected read can subscribe directly to the reaching binding state.
  // Its own completion remains the guard, even across a long identity path.
  std::vector<FlowPoint> read_sources;
  // Retain the original sparse path map until the joint solve ends.
  std::optional<BindingPathIndex> forwarding;
  bool complete_paths = false;
  std::vector<std::uint8_t> reachable;
};
[[nodiscard]] std::variant<FlowValueStates,TreeStructureError> BuildFlowValueStates(
    const RecoveryFlow&, FlowReachability* = nullptr, const FunctionTree* = nullptr, const FlowEffectInput* = nullptr,
    std::optional<BindingActions>* retain_actions = nullptr,
    std::optional<BindingPathIndex>* retain_paths = nullptr, bool project_reads = false);
}
#endif
