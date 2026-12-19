// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_SOURCE_BINDING_ACTIONS_H_
#define ABCD_SOURCE_BINDING_ACTIONS_H_
#include "recovery_flow.h"
#include <algorithm>
#include <limits>
#include <span>
namespace abcd::source {
// Only point/binding pairs survive effect refinement. Edges, callbacks and
// reachability are deliberately absent. The owning projection fixes the IDs.
class BindingActions {
 public:
  struct Action {FlowPoint point;SymbolId binding;auto operator<=>(const Action&)const=default;};
  explicit BindingActions(const RecoveryFlow& flow) {
    using Error=TreeStructureError;
    const auto count=flow.events.size();
    actions.reserve(flow.definitions.size());
    for(const auto& definition:flow.definitions){actions.push_back({definition.point,definition.binding});}
    for(const auto& reference:flow.references){if(reference.kind==FlowReferenceKind::kWrite)actions.push_back({reference.point,reference.binding});}
    for (std::size_t i=0;i<flow.bindings.size();++i) {
      const auto& binding=flow.bindings[i];
      if (binding.allocation) actions.push_back({*binding.allocation,SymbolId{static_cast<std::uint32_t>(i)}});
      if (binding.exposure==FlowBindingExposure::kObservable &&
          binding.kind!=BindingKind::kCompilerTemporary) observable=true;
    }
    const auto action_less=[&](const Action& a,const Action& b){return a<b;};
    if (!std::is_sorted(actions.begin(),actions.end(),action_less))
      std::sort(actions.begin(),actions.end(),action_less);
    // Sorted actions already delimit every row. Fill skipped points with
    // the current offset as we compact duplicates, including empty gaps.
    if (actions.empty()) return;
    RequireTree(actions.back().point.value < count, Error::kOwnership);
    action_offsets.reserve(static_cast<std::size_t>(actions.back().point.value) + 2);
    std::uint32_t used = 0;
    for (const auto action : actions) {
      if (used && actions[used - 1] == action) continue;
      RequireTree(used < UINT32_MAX, Error::kResourceLimit);
      if (action.point.value >= action_offsets.size())
        action_offsets.resize(static_cast<std::size_t>(action.point.value) + 1, used);
      actions[used++] = action;
    }
    actions.resize(used);
    action_offsets.push_back(used);
  }
  std::span<const Action> ActionsAt(FlowPoint point) const {
    if(action_offsets.empty() || point.value >= action_offsets.size() - 1)return {};
    const auto first=action_offsets[point.value];
    const auto last=action_offsets[static_cast<std::size_t>(point.value)+1];
    return std::span<const Action>{actions}.subspan(first,last-first);
  }
  std::size_t Size() const { return actions.size(); }
  bool HasObservableBinding() const { return observable; }
 private:
  bool observable=false;
  std::vector<Action> actions;
  std::vector<std::uint32_t> action_offsets;
};
// Short flows propagate directly and never need a retained action table.
inline constexpr std::size_t kDirectBindingFlowSize = 128;
}
#endif
