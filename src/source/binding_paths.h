// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_SOURCE_BINDING_PATHS_H_
#define ABCD_SOURCE_BINDING_PATHS_H_
#include "flow_dominance.h"
#include <bit>
#include "binding_actions.h"
#include "../phase_arena.h"

namespace abcd::source {
// Pointer-free path data can move with a projection. Callback boundaries
// belong only to the conservative solve and are never consulted by liveness.
struct BindingPathIndex {
  // Internal links name branch rows. At a singleton interval the link
  // itself names a point, so no leaf allocation or leaf load is needed.
  struct MapNode {FlowLink left,right;};
  std::vector<MapNode> maps;
  struct State {FlowLink map;FlowPoint root;FlowOptionalId<FlowPoint> callback;std::uint32_t depth=0;};
  std::vector<State> states;
  LiveBinding Forward(const RecoveryFlow& flow, LiveBinding fact) const {
    if (states[fact.point.value].root == fact.point || flow.bindings[fact.binding.value].MayBeChangedByUserCode()) return fact;
    const auto edge = flow.events[fact.point.value].incoming;
    if (!edge || flow.edges[*edge].incoming ||
        flow.TransferBinding(fact.binding, flow.edges[*edge]) != FlowUnitTransfer::kPreserved)
      return fact;
    return Lookup(flow, fact, false);
  }
  // Caller has verified point, binding and reachability in this projection.
  LiveBinding Lookup(const RecoveryFlow& flow, LiveBinding fact, bool callbacks) const {
    const auto& state=states[fact.point.value];
    if(state.root==fact.point)return fact;
    auto point=state.root;auto node=state.map;
    std::size_t first=0,last=flow.bindings.size();
    while(node) {
      if(last-first==1){point=FlowPoint{*node};break;}
      const auto middle=first+(last-first)/2;
      if(fact.binding.value<middle){node=maps[*node].left;last=middle;}
      else {node=maps[*node].right;first=middle;}
    }
    if(callbacks&&state.callback&&flow.bindings[fact.binding.value].MayBeChangedByUserCode()&&
        states[point.value].depth<states[state.callback->value].depth)point=*state.callback;
    return LiveBinding{point,fact.binding};
  }
};
class BindingPaths : private BindingPathIndex {
 public:
  BindingPaths(const RecoveryFlow& flow, const BindingActions& actions, std::span<const std::uint8_t> reachable = {},
      std::vector<SoleFlowEdge> supplied_parents = {}) : flow(flow),reachable(reachable) {
    using Error=TreeStructureError;
    const auto count=flow.events.size();
    RequireTree(count<=UINT32_MAX,Error::kResourceLimit);
    PhaseArena memory;
    std::pmr::vector<FlowPoint> pending(&memory);
    std::size_t expected = count;
    // Single-predecessor regions form a forest even when a node branches.
    // This is sparse evaluation graph construction, never a recovery admission:
    // every other edge is retained at an explicit join/unit boundary.
    const auto boundary=[&](FlowPoint point) {
      const auto& event=flow.events[point.value];
      return event.ResetsScopeUnit()||event.ResetsLoopUnit();
    };
    const auto same_context=[&](const FlowEdge& edge) {
      if(boundary(edge.from)||boundary(edge.to))return false;
      if(!flow.scopes)return true;
      const auto& scopes=*flow.scopes;
      const auto unchanged=[&](const auto& contexts) {
        // An absent context table stays absent; TransferBinding still rejects
        // units requiring it. Partial tables cannot certify interval equality.
        if(contexts.empty())return true;
        if(contexts.size()!=count)return false;
        const auto& from=contexts[edge.from.value];const auto& to=contexts[edge.to.value];
        return from.before==from.after&&from.after==to.before&&to.before==to.after;
      };
      return unchanged(scopes.events)&&unchanged(scopes.loop_events);
    };
    const bool supplied=!supplied_parents.empty();
    RequireTree((!supplied || supplied_parents.size()==count) && (reachable.empty() || reachable.size()==count), Error::kOwnership);
    std::pmr::vector<SoleFlowEdge> local(&memory);
    if (!supplied) local.resize(count);
    const auto parents = supplied ? std::span(supplied_parents) : std::span(local);
    states.resize(count);
    for(std::size_t i=0;i<count;++i) {
      // Rootless cycles are possible in all-point liveness. Leave
      // identity in place until a rooted traversal proves a shortcut.
      states[i].root = FlowPoint{static_cast<std::uint32_t>(i)};
      if (!reachable.empty() && !reachable[i]) {
        --expected;
        if (flow.events[i].incoming || flow.events[i].outgoing) complete_ = false;
        continue;
      }
      if (!supplied) for (auto edge = flow.events[i].incoming; edge; edge = flow.edges[*edge].incoming) {
        RequireTree(flow.edges[*edge].from.value<count,Error::kTarget);
        if (reachable.empty() || reachable[flow.edges[*edge].from.value]) parents[i].Add(*edge);
      }
      const auto parent = parents[i].Only();
      if (FlowPoint{static_cast<std::uint32_t>(i)} == flow.entry || !parent || !same_context(flow.edges[*parent])) {
        parents[i].Reset();
        pending.push_back({static_cast<std::uint32_t>(i)});
      }
    }
    // Path-copying array: O(log B) per actual binding action, O(log B) per
    // query. No B-element environment copy and no graph walk per binding.
    // Estimate one root-to-leaf update per action. Branches may need
    // more, unreachable actions none. Grow normally beyond the estimate.
    if (flow.bindings.size() > 1 && actions.Size()) {
      const auto depth = std::bit_width(flow.bindings.size() - 1);
      const auto sites = std::min(expected, actions.Size());
      if (sites <= maps.max_size() / depth) maps.reserve(sites * depth);
    }
    const auto set=[&](auto&& self,FlowLink prior,std::size_t first,std::size_t last,SymbolId binding,FlowPoint value)->FlowLink {
      RequireTree(first<last&&binding.value>=first&&binding.value<last,Error::kBinding);
      if (last-first == 1) return FlowLink{value.value};
      RequireTree(maps.size()<std::numeric_limits<std::uint32_t>::max(),Error::kResourceLimit);
      const auto id=maps.size();maps.push_back(prior?maps[*prior]:MapNode{});
      const auto middle=first+(last-first)/2;
      if(binding.value<middle){const auto child=self(self,maps[id].left,first,middle,binding,value);maps[id].left=child;}
      else {const auto child=self(self,maps[id].right,middle,last,binding,value);maps[id].right=child;}
      return FlowLink{id};
    };
    std::size_t visited=0;
    while(!pending.empty()) {
      const auto point=pending.back();pending.pop_back();++visited;
      // Install the child state while visiting the edge. Its sole parent
      // is final, and sibling paths keep independent action destinations.
      for(auto edge=flow.events[point.value].outgoing;edge;edge=flow.edges[*edge].outgoing) {
        const auto& route = flow.edges[*edge];
        const auto target = route.to;
        RequireTree(target.value<count,Error::kTarget);
        if (!parents[target.value].Is(*edge)) continue;
        auto& state = states[target.value];
        state = states[route.from.value];
        ++state.depth;
        for (const auto& action : actions.ActionsAt(route.from))
          state.map = set(set, state.map, 0, flow.bindings.size(), action.binding, target);
        if (flow.events[route.from.value].MayInvokeUserCode(route.completion)) state.callback = target;
        pending.push_back(target);
      }
    }
    if (!reachable.empty()) RequireTree(visited == expected, Error::kOwnership);
  }
  LiveBinding Forward(LiveBinding fact) const { return BindingPathIndex::Forward(flow, fact); }
  bool Complete() const { return complete_; }
  BindingPathIndex ReleaseReachable() && {
    return std::move(static_cast<BindingPathIndex&>(*this));
  }
  std::optional<BindingPathIndex> ReleaseComplete() && {
    if (!complete_) return {};
    return std::move(static_cast<BindingPathIndex&>(*this));
  }
  LiveBinding Source(LiveBinding fact, bool callbacks) const {
    using Error=TreeStructureError;
    const auto count=states.size();
    RequireTree(!callbacks || !structural_only_, Error::kOwnership);
    RequireTree(fact.point.value<count&&fact.binding.value<flow.bindings.size(),Error::kOwnership);
    if(!reachable.empty()&&!reachable[fact.point.value])return fact;
    return Lookup(flow, fact, callbacks);
  }
 private:
  friend struct RecoveryProjection;
  BindingPaths(const RecoveryFlow& owner, BindingPathIndex&& data)
      : BindingPathIndex(std::move(data)), flow(owner), structural_only_(true) {}
  const RecoveryFlow& flow;
  std::span<const std::uint8_t> reachable;
  bool complete_ = true;
  bool structural_only_ = false;
};
std::variant<FlowLiveness,TreeStructureError> AnalyzeInitializerLiveness(
    const RecoveryFlow&, const BindingActions* = nullptr);
std::variant<FlowDemand,TreeStructureError> AnalyzeInitializerDemand(
    const RecoveryFlow&, const BindingActions*);
}
#endif
