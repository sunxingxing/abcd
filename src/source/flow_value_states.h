// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_VALUE_STATES_H_
#define ABCD_SOURCE_FLOW_VALUE_STATES_H_
#include "flow_liveness.h"
#include "flow_dominance.h"
#include "binding_paths.h"
namespace abcd::source {
// The kind solver requires a unique binding per write event. General value
// states allow multiple bindings, so defer rejection to that consumer.
class FlowWrites {
 public:
  // A physical event names at most one definition. Matching that exact
  // point and binding proves uniqueness for the whole covered prefix.
  // Only the remaining references can introduce additional actions.
  template<class Read>
  BindingActions::WriteTail Index(const RecoveryFlow& flow, Read read) {
    Clear();
    const std::span<const FlowReference> refs{flow.references};
    auto first = refs.size();
    for (std::size_t i = 0; i < refs.size(); ++i) {
      const auto& ref = refs[i];
      if (ref.point.value >= flow.events.size()) unique_ = false;
      if (ref.kind == FlowReferenceKind::kRead) {
        read(ref);
        continue;
      }
      if (first != refs.size()) {
        Observe(ref, flow.events.size());
        continue;
      }
      if (ref.point.value < flow.events.size() && ref.binding.value != UINT32_MAX) {
        const auto id = flow.events[ref.point.value].definition;
        if (id && id->value < flow.definitions.size()) {
          const auto& def = flow.definitions[id->value];
          if (def.point == ref.point && def.binding == ref.binding) continue;
        }
      }
      // A later unbacked write can conflict with an earlier covered one.
      // Replay the prefix exactly once, then index the suffix as we go.
      first = i;
      for (const auto& prior : refs.first(i + 1)) Observe(prior, flow.events.size());
    }
    return {flow, first};
  }
  void Clear() { unique_ = true; writes_.clear(); }
  bool SupportsKindSolver() const { return unique_; }
  // Consult only after the event's own definition has been handled.
  bool ContainsAfterDefinition(FlowPoint point, SymbolId binding) const {
    return point.value < writes_.size() && writes_[point.value] == binding;
  }
 private:
  void Observe(const FlowReference&, std::size_t events);
  bool unique_ = true;
  std::vector<FlowOptionalId<SymbolId>> writes_;
};
// Only these columns can be detached after a solve. No graph pointer,
// executable edge, readiness state or binding proof travels with them.
struct FlowValueStorage {
  FlowWrites writes;
  std::vector<LiveBinding> states;
  // Canonical source point for the same binding. A self entry keeps the
  // original state, so no optional tag or repeated binding is needed.
  std::vector<FlowPoint> canonical;
  // A projected read can subscribe directly to the reaching binding state.
  // Its own completion remains the guard, even across a long identity path.
  // Empty means all reads use their reference points. Otherwise indexed by
  // reference ordinal, with write slots ignored by the solver.
  std::vector<FlowPoint> read_sources;
  void Clear() {
    writes.Clear();
    states.clear();
    canonical.clear();
    read_sources.clear();
  }
};
// Sparse evaluation states, not storage liveness. A forwarding state keeps
// its own last completion guard; its source skips only unchanged unit/value
// transport. Joins, successful writes and callback clobbers remain explicit.
struct FlowValueStates : FlowValueStorage {
  const FunctionTree* tree=nullptr;
  const FlowEffectInput* completion=nullptr;
  const RecoveryFlow* owner=nullptr;
  FlowTopologyStamp topology{};
  // Retain the original sparse path map until the joint solve ends.
  std::optional<BindingPathIndex> forwarding;
  bool complete_paths = false;
  // Only the builder can prove identity for the entire published order.
  // Keep its extent so a truncated explicit column is never taken as proof.
  std::size_t identity_count = 0;
  bool HasCanonicalLayout() const {
    return identity_count ? canonical.empty() && identity_count == states.size()
                          : canonical.size() == states.size();
  }
  FlowPoint CanonicalPoint(std::size_t i) const {
    return identity_count ? states[i].point : canonical[i];
  }
  // Only conservative reachability travels with the structural snapshot.
  // Refined liveness always computes its own reachable set.
  using Points = std::vector<std::uint8_t>;
  std::variant<Points, SharedFlowTopologyIndex> reachability;
  [[nodiscard]] std::span<const std::uint8_t> Reachable() const {
    if (const auto* points = std::get_if<Points>(&reachability)) return *points;
    const auto& index = std::get<SharedFlowTopologyIndex>(reachability);
    return index ? std::span<const std::uint8_t>(index->reachable) : std::span<const std::uint8_t>{};
  }
  void RetirePoints(Points& spare) {
    if (auto* points = std::get_if<Points>(&reachability); points && points->capacity() > spare.capacity())
      points->swap(spare);
    spare.clear();
  }
};
// A live projection may still own an action index or a complete forest.
// Only empty capacity is available to the next independent proposal.
struct BindingWorkBuffers {
  BindingActions::Storage actions;
  BindingPathIndex paths;
  FlowInitializationBuffers initialization;
};
[[nodiscard]] std::variant<FlowValueStates,TreeStructureError> BuildFlowValueStates(
    const RecoveryFlow&, FlowReachability* = nullptr, const FunctionTree* = nullptr, const FlowEffectInput* = nullptr,
    std::optional<BindingActions>* retain_actions = nullptr,
    std::optional<BindingPathIndex>* retain_paths = nullptr, bool project_reads = false,
    FlowValueStorage* spare = nullptr, BindingWorkBuffers* buffers = nullptr,
    const RecoveryFlow::BindingTransfers* transfers = nullptr,
    FlowReadLayout reads = FlowReadLayout::kPhysical);
}
#endif
