// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "method_performance.h"
#include "flow_value_states.h"
#include "flow_dominance.h"
#include "live_bindings.h"
#include <algorithm>
#include <limits>
#include <stdexcept>
namespace abcd::source {
std::variant<FlowValueStates,TreeStructureError> BuildFlowValueStates(
    const RecoveryFlow& flow,analysis::SemanticBudget allowance, FlowReachability* reached) {
  using Error=TreeStructureError;
  try {
    const MethodPerformanceScope performance(MethodPhase::kFlowValueStates, true);
    TreeCheckBudget budget(allowance);auto& memory = *std::pmr::new_delete_resource();
    FlowValueStates result;result.owner=&flow;result.topology=flow.TopologyStamp();
    const auto count=flow.events.size();
    RequireTree(count<=std::numeric_limits<std::uint32_t>::max(),Error::kResourceLimit);
    std::pmr::vector<FlowPoint> pending(&memory);
    std::vector<SoleFlowEdge> parents;
    if (reached) {
      budget.Admit(reached->Bytes(), 1);
      auto adjacency = reached->Take(flow);
      result.reachable = std::move(adjacency.points);
      parents = std::move(adjacency.incoming);
    } else {
      budget.Array(result.reachable, count);
      if (count) {
        RequireTree(flow.entry.value < count, Error::kTarget);
        pending.push_back(flow.entry);
        result.reachable[flow.entry.value] = 1;
      }
      while (!pending.empty()) {
        budget.Step();
        const auto point = pending.back();
        pending.pop_back();
        for (auto edge = flow.events[point.value].outgoing; edge; edge = flow.edges[*edge].outgoing) {
          budget.Step();
          const auto target = flow.edges[*edge].to;
          RequireTree(target.value < count, Error::kTarget);
          if (!result.reachable[target.value]) {
            result.reachable[target.value] = 1;
            pending.push_back(target);
          }
        }
      }
    }
    LiveBindings facts(budget, flow.events.size(), flow.bindings.size());
    std::pmr::vector<LiveBinding> queries(&memory);
    const auto add=[&](LiveBinding fact){if(facts.Insert(fact))queries.push_back(fact);};
    for(const auto& reference:flow.references){budget.Step();if(reference.kind==FlowReferenceKind::kRead)add({reference.point,reference.binding});}
    for(std::size_t i=0;i<count;++i){budget.Step();if(flow.events[i].read)add({FlowPoint{static_cast<std::uint32_t>(i)},*flow.events[i].read});}
    for(const auto& definition:flow.definitions){budget.Step();if(definition.input)add({definition.input->point,definition.input->binding});}
    for(const auto& input:flow.captured_inputs) {
      budget.Step();RequireTree(input.value.point.value<count&&input.value.binding.value<flow.bindings.size(),Error::kOwnership);
      add({input.value.point,input.value.binding});
    }
    if (queries.empty()) {
      result.retained_bytes = result.reachable.capacity();
      result.allocated_bytes = budget.Bytes();
      result.work = budget.Work();
      return result;
    }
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
    if (!reached) budget.Array(parents, count);
    for(std::size_t i=0;i<count;++i) {
      budget.Step();if(!result.reachable[i])continue;
      if (!reached) for (auto edge = flow.events[i].incoming; edge; edge = flow.edges[*edge].incoming) {
        budget.Step();
        if (result.reachable[flow.edges[*edge].from.value]) parents[i].Add(*edge);
      }
      const auto parent = parents[i].Only();
      if (FlowPoint{static_cast<std::uint32_t>(i)} == flow.entry || !parent || !same_context(flow.edges[*parent])) {
        parents[i].Reset();
        pending.push_back({static_cast<std::uint32_t>(i)});
      }
    }
    struct Action {FlowPoint point;SymbolId binding;auto operator<=>(const Action&)const=default;};
    std::pmr::vector<Action> actions(&memory);
    for(const auto& definition:flow.definitions){budget.Step();actions.push_back({definition.point,definition.binding});}
    for(const auto& reference:flow.references){budget.Step();if(reference.kind==FlowReferenceKind::kWrite)actions.push_back({reference.point,reference.binding});}
    for(std::size_t i=0;i<flow.bindings.size();++i){budget.Step();if(flow.bindings[i].allocation)actions.push_back({*flow.bindings[i].allocation,SymbolId{static_cast<std::uint32_t>(i)}});}
    const auto action_less=[&](const Action& a,const Action& b){budget.Step();return a<b;};
    std::sort(actions.begin(),actions.end(),action_less);
    actions.erase(std::unique(actions.begin(),actions.end()),actions.end());
    // Every forest edge examines only the actions at its predecessor.
    // Keep point order, but find its row without searching all action sites.
    std::pmr::vector<std::uint32_t> action_offsets(&memory);
    if(!actions.empty()) {
      RequireTree(actions.size()<=std::numeric_limits<std::uint32_t>::max(),Error::kResourceLimit);
      budget.Step(count+1);action_offsets.resize(count+1);
      for(const auto& action:actions) {
        budget.Step();RequireTree(action.point.value<count,Error::kOwnership);
        ++action_offsets[static_cast<std::size_t>(action.point.value)+1];
      }
      for(std::size_t i=1;i<action_offsets.size();++i) {
        budget.Step();action_offsets[i]+=action_offsets[i-1];
      }
    }
    const auto actions_at=[&](FlowPoint point) -> std::span<const Action> {
      budget.Step();if(action_offsets.empty())return {};
      const auto first=action_offsets[point.value];
      const auto last=action_offsets[static_cast<std::size_t>(point.value)+1];
      return std::span<const Action>{actions}.subspan(first,last-first);
    };
    // Path-copying array: O(log B) per actual binding action, O(log B) per
    // query. No B-element environment copy and no graph walk per binding.
    struct MapNode {FlowLink left,right;FlowPoint value;};
    std::pmr::vector<MapNode> maps(&memory);
    struct State {FlowLink map;FlowPoint root;FlowOptionalId<FlowPoint> callback;std::uint32_t depth=0;};
    std::pmr::vector<State> states(&memory);states.resize(count);budget.Step(count);
    const auto set=[&](auto&& self,FlowLink prior,std::size_t first,std::size_t last,SymbolId binding,FlowPoint value)->FlowLink {
      budget.Step();RequireTree(first<last&&binding.value>=first&&binding.value<last,Error::kBinding);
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
      budget.Step();const auto point=pending.back();pending.pop_back();++visited;
      auto& state=states[point.value];
      if(const auto parent=parents[point.value].Only()) {
        const auto& edge=flow.edges[*parent];state=states[edge.from.value];++state.depth;
        for(const auto& action:actions_at(edge.from)) {
          budget.Step();state.map=set(set,state.map,0,flow.bindings.size(),action.binding,point);
        }
        if(flow.events[edge.from.value].MayInvokeUserCode(edge.completion))state.callback=point;
      } else state.root=point;
      for(auto edge=flow.events[point.value].outgoing;edge;edge=flow.edges[*edge].outgoing) {
        budget.Step();const auto target=flow.edges[*edge].to;if(parents[target.value].Is(*edge))pending.push_back(target);
      }
    }
    std::size_t reached=0;for(const auto value:result.reachable){budget.Step();reached+=value!=0;}
    RequireTree(visited==reached,Error::kOwnership);
    const auto canonical=[&](LiveBinding fact) {
      RequireTree(fact.point.value<count&&fact.binding.value<flow.bindings.size(),Error::kOwnership);
      if(!result.reachable[fact.point.value])return fact;
      const auto& state=states[fact.point.value];auto point=state.root;auto node=state.map;
      std::size_t first=0,last=flow.bindings.size();
      while(node) {
        budget.Step();if(last-first==1){point=maps[*node].value;break;}
        const auto middle=first+(last-first)/2;
        if(fact.binding.value<middle){node=maps[*node].left;last=middle;}
        else {node=maps[*node].right;first=middle;}
      }
      if(flow.bindings[fact.binding.value].MayBeChangedByUserCode()&&state.callback&&
          states[point.value].depth<states[state.callback->value].depth)point=*state.callback;
      return LiveBinding{point,fact.binding};
    };
    while(!queries.empty()) {
      budget.Step();const auto fact=queries.back();queries.pop_back();
      if(!result.reachable[fact.point.value])continue;
      const auto source=canonical(fact);if(source!=fact){add(source);continue;}
      for(auto edge=flow.events[fact.point.value].incoming;edge;edge=flow.edges[*edge].incoming) {
        budget.Step();const auto& incoming=flow.edges[*edge];
        if(!result.reachable[incoming.from.value]||flow.TransferBinding(fact.binding,incoming)!=FlowUnitTransfer::kPreserved)continue;
        const auto definition=flow.events[incoming.from.value].definition;
        if(definition&&flow.definitions[definition->value].binding==fact.binding)continue;
        // Allocation actions are value boundaries too, but only the common
        // transfer above decides whether the unit survives an allocation.
        const auto row=actions_at(incoming.from);
        const auto action=std::lower_bound(row.begin(),row.end(),fact.binding,[&](const Action& a,SymbolId b) {
          budget.Step();return a.binding<b;
        });
        if(action!=row.end()&&action->binding==fact.binding)continue;
        add({incoming.from,fact.binding});
      }
    }
    // Only the canonical state maps survive into publication. The traversal
    // vectors and action index own no facts needed by the output.
    decltype(pending){std::move(pending)};
    const auto parent_bytes = parents.capacity() * sizeof(SoleFlowEdge);
    decltype(parents){std::move(parents)};
    budget.Release(parent_bytes);
    decltype(actions){std::move(actions)};
    decltype(action_offsets){std::move(action_offsets)};
    decltype(queries){std::move(queries)};
    facts.Publish(result.states);
    budget.Array(result.canonical,result.states.size());
    for(std::size_t i=0;i<result.states.size();++i){budget.Step();result.canonical[i]=canonical(result.states[i]).point;}
    result.retained_bytes=result.states.capacity()*sizeof(LiveBinding)+result.canonical.capacity()*sizeof(FlowPoint)+result.reachable.capacity();
    result.allocated_bytes=budget.Bytes();result.work=budget.Work();return result;
  }catch(Error error){return error;}catch(const std::bad_alloc&){return Error::kResourceLimit;}
  catch(const std::length_error&){return Error::kResourceLimit;}
}
}
