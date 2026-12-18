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
    actions.erase(std::unique(actions.begin(),actions.end()),actions.end());
    // Every forest edge examines only the actions at its predecessor.
    // Keep point order, but find its row without searching all action sites.
    if(!actions.empty()) {
      RequireTree(actions.size()<=std::numeric_limits<std::uint32_t>::max(),Error::kResourceLimit);
      action_offsets.resize(count+1);
      for(const auto& action:actions) {
        RequireTree(action.point.value<count,Error::kOwnership);
        ++action_offsets[static_cast<std::size_t>(action.point.value)+1];
      }
      for(std::size_t i=1;i<action_offsets.size();++i) {
        action_offsets[i]+=action_offsets[i-1];
      }
    }
  }
  std::span<const Action> ActionsAt(FlowPoint point) const {
    if(action_offsets.empty())return {};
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
