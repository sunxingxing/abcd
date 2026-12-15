// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_SOURCE_BINDING_PATHS_H_
#define ABCD_SOURCE_BINDING_PATHS_H_
#include "flow_dominance.h"

namespace abcd::source {
class BindingPaths {
 public:
  struct Action {FlowPoint point;SymbolId binding;auto operator<=>(const Action&)const=default;};
  BindingPaths(const RecoveryFlow& flow, std::span<const std::uint8_t> reachable = {},
      std::vector<SoleFlowEdge> parents = {}) : flow(flow),reachable(reachable) {
    using Error=TreeStructureError;
    const auto count=flow.events.size();
    RequireTree(count<=UINT32_MAX,Error::kResourceLimit);
    std::vector<FlowPoint> pending;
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
    const bool supplied=!parents.empty();
    RequireTree((!supplied || parents.size()==count) && (reachable.empty() || reachable.size()==count), Error::kOwnership);
    if (!supplied) parents.resize(count);
    for(std::size_t i=0;i<count;++i) {
      if(!reachable.empty()&&!reachable[i])continue;
      RequireTree((!supplied || parents.size()==count) && (reachable.empty() || reachable.size()==count), Error::kOwnership);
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
    for(const auto& definition:flow.definitions){actions.push_back({definition.point,definition.binding});}
    for(const auto& reference:flow.references){if(reference.kind==FlowReferenceKind::kWrite)actions.push_back({reference.point,reference.binding});}
    for(std::size_t i=0;i<flow.bindings.size();++i){if(flow.bindings[i].allocation)actions.push_back({*flow.bindings[i].allocation,SymbolId{static_cast<std::uint32_t>(i)}});}
    const auto action_less=[&](const Action& a,const Action& b){return a<b;};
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
    // Path-copying array: O(log B) per actual binding action, O(log B) per
    // query. No B-element environment copy and no graph walk per binding.
    states.resize(count);
    // Liveness includes unreachable cycles. Their predecessor chains can
    // lack a root; keep identity until a rooted traversal proves a skip.
    if(reachable.empty())for(std::uint32_t i=0;i<count;++i)states[i].root=FlowPoint{i};
    const auto set=[&](auto&& self,FlowLink prior,std::size_t first,std::size_t last,SymbolId binding,FlowPoint value)->FlowLink {
      RequireTree(first<last&&binding.value>=first&&binding.value<last,Error::kBinding);
      RequireTree(maps.size()<std::numeric_limits<std::uint32_t>::max(),Error::kResourceLimit);
      const auto id=maps.size();maps.push_back(prior?maps[*prior]:MapNode{});
      if(last-first==1){maps[id].value=value;return FlowLink{id};}
      const auto middle=first+(last-first)/2;
      if(binding.value<middle){const auto child=self(self,maps[id].left,first,middle,binding,value);maps[id].left=child;}
      else {const auto child=self(self,maps[id].right,middle,last,binding,value);maps[id].right=child;}
      return FlowLink{id};
    };
    std::size_t visited=0;
    while(!pending.empty()) {
      const auto point=pending.back();pending.pop_back();++visited;
      auto& state=states[point.value];
      if(const auto parent=parents[point.value].Only()) {
        const auto& edge=flow.edges[*parent];state=states[edge.from.value];++state.depth;
        for(const auto& action:ActionsAt(edge.from)) {
          state.map=set(set,state.map,0,flow.bindings.size(),action.binding,point);
        }
        if(flow.events[edge.from.value].MayInvokeUserCode(edge.completion))state.callback=point;
      } else state.root=point;
      for(auto edge=flow.events[point.value].outgoing;edge;edge=flow.edges[*edge].outgoing) {
        const auto target=flow.edges[*edge].to;
        RequireTree(target.value<count,Error::kTarget);
        if(parents[target.value].Is(*edge))pending.push_back(target);
      }
    }
    if(!reachable.empty()) {
      const auto reached=std::ranges::count(reachable,std::uint8_t{1});
      RequireTree(visited==static_cast<std::size_t>(reached),Error::kOwnership);
    }
  }
  LiveBinding Source(LiveBinding fact, bool callbacks) const {
    using Error=TreeStructureError;
    const auto count=states.size();


    RequireTree(fact.point.value<count&&fact.binding.value<flow.bindings.size(),Error::kOwnership);
    if(!reachable.empty()&&!reachable[fact.point.value])return fact;
    const auto& state=states[fact.point.value];
    if(state.root==fact.point)return fact;
    auto point=state.root;auto node=state.map;
    std::size_t first=0,last=flow.bindings.size();
    while(node) {
      if(last-first==1){point=maps[*node].value;break;}
      const auto middle=first+(last-first)/2;
      if(fact.binding.value<middle){node=maps[*node].left;last=middle;}
      else {node=maps[*node].right;first=middle;}
    }
    if(callbacks&&state.callback&&flow.bindings[fact.binding.value].MayBeChangedByUserCode()&&
        states[point.value].depth<states[state.callback->value].depth)point=*state.callback;
    return LiveBinding{point,fact.binding};
  }
  std::span<const Action> ActionsAt(FlowPoint point) const {
    if(action_offsets.empty())return {};
    const auto first=action_offsets[point.value];
    const auto last=action_offsets[static_cast<std::size_t>(point.value)+1];
    return std::span<const Action>{actions}.subspan(first,last-first);
  }
 private:
  const RecoveryFlow& flow;
  std::span<const std::uint8_t> reachable;
  std::vector<Action> actions;
  std::vector<std::uint32_t> action_offsets;
  struct MapNode {FlowLink left,right;FlowPoint value;};
  std::vector<MapNode> maps;
  struct State {FlowLink map;FlowPoint root;FlowOptionalId<FlowPoint> callback;std::uint32_t depth=0;};
  std::vector<State> states;
};
std::variant<FlowLiveness,TreeStructureError> AnalyzeInitializerLiveness(const RecoveryFlow&);
}
#endif
