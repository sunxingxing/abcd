// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "flow_units.h"
#include "flow_cycles.h"
#include "flow_dominance.h"
#include "recovery_scratch.h"
#include <algorithm>
#include <map>
#include <set>
#include <tuple>
namespace abcd::source {
std::variant<FlowUnitRelations,TreeStructureError> AnalyzeFlowUnits(
    const RecoveryFlow& flow,std::span<const FlowUnitQuery> queries, FlowDominanceCache* shared) {
  using Error=TreeStructureError;
  try {
    PhaseArena memory;FlowUnitRelations result;
    result.queries.resize(queries.size());
    if(queries.empty())return result;
    using Key=std::tuple<ScopeId,std::optional<FlowPoint>,FlowBindingLifetime,std::optional<FlowPoint>>;
    const auto less=[&](const auto& a,const auto& b){return a<b;};
    std::pmr::map<Key,std::size_t,decltype(less)> index(less,&memory);
    struct Group {FlowUnitQuery query;FlowUnitRelation relation=FlowUnitRelation::kEquivalent;std::optional<FlowComponentId> first;};
    std::pmr::vector<Group> groups(&memory);
    std::pmr::vector<std::optional<std::size_t>> selected(&memory);
    std::pmr::set<std::pair<SymbolId,std::size_t>,decltype(less)> requests(less,&memory);
    std::pmr::vector<std::optional<std::size_t>> heads(&memory),next(&memory);
    for(std::size_t i=0;i<queries.size();++i) {
      const auto query=queries[i];
      RequireTree(query.current.value<flow.bindings.size(),Error::kBinding);
      const auto& binding=flow.bindings[query.current.value];result.queries[i]=FlowUnitRelation::kUnmodeled;
      if(!flow.scopes||query.original.value>=flow.scopes->Regions().size()||
          flow.BindingUnit(query.current)!=FlowUnitCapability::kCurrent)continue;
      if(const auto* scope=std::get_if<ScopeBindingLifetime>(&binding.lifetime);scope&&scope->scope==query.original&&!query.reset) {
        // Equal reset functions prove identity for all traces, including
        // captures. An extra allocation point must be an existing scope reset.
        const auto point=binding.allocation;
        if(!point||(point->value<flow.events.size()&&flow.events[point->value].scope==query.original&&
            flow.events[point->value].ResetsScopeUnit())) {
          result.queries[i]=FlowUnitRelation::kEquivalent;continue;
        }
      }
      if(binding.MayBeChangedByUserCode()&&!flow.unit_captures_complete)continue;
      // Identical reset functions above already settled these queries. Only
      // an unresolved query needs the per-binding reverse observation index.
      if (selected.empty()) {
        selected.resize(queries.size());
        next.resize(queries.size());
        heads.resize(flow.bindings.size());
      }
      const Key key{query.original,query.reset,binding.lifetime,binding.allocation};
      const auto [at,inserted]=index.try_emplace(key,groups.size());
      if(inserted)groups.push_back({query});selected[i]=at->second;
      if(requests.emplace(query.current,at->second).second){next[i]=heads[query.current.value];heads[query.current.value]=i;}
    }
    if(!groups.empty()) {
      FlowDominanceCache local(flow);
      const FlowDominance* dominance = nullptr;
      if(std::any_of(groups.begin(),groups.end(),[](const auto& group){return group.query.reset.has_value();})) {
        dominance = &(shared ? *shared : local).For(flow);
      }
      auto analyzed=AnalyzeFlowCycles(flow);
      if(const auto* error=std::get_if<Error>(&analyzed))throw *error;
      const auto& cycles=std::get<FlowCycles>(analyzed);
      RequireTree(flow.entry.value < flow.events.size(), Error::kTarget);
      // Both analyses follow every live completion from this exact entry.
      // A reset proof already computed reachability as part of dominance.
      std::pmr::vector<std::uint8_t> reached(&memory);
      if (!dominance) {
        reached.resize(flow.events.size());
        PhaseArena search;
        std::pmr::vector<FlowPoint> visits(&search);
        reached[flow.entry.value] = 1;
        visits.push_back(flow.entry);
        while (!visits.empty()) {
          const auto point = visits.back();
          visits.pop_back();
          for (auto e = flow.events[point.value].outgoing; e; e = flow.edges[*e].outgoing) {
            const auto to = flow.edges[*e].to;
            RequireTree(to.value < reached.size(), Error::kTarget);
            if (reached[to.value]) continue;
            reached[to.value] = 1;
            visits.push_back(to);
          }
        }
      }
      const auto reachable = [&](FlowPoint point) {
        return dominance ? dominance->Tree().nodes[point.value].begin != 0 : reached[point.value] != 0;
      };
      using Observation=std::pair<FlowPoint,std::size_t>;
      std::pmr::vector<Observation> observations(&memory);
      const auto observe=[&](FlowPoint point,SymbolId binding) {
        RequireTree(point.value<flow.events.size()&&binding.value<heads.size(),Error::kOwnership);
        if(!reachable(point))return;
        for(auto q=heads[binding.value];q;q=next[*q]) {
          const auto group=*selected[*q];const auto original=groups[group].query.original;
          const auto old=flow.scopes->Presence(original,point,FlowScopePhase::kBefore);
          if(const auto reset=groups[group].query.reset;reset&&
              (reset->value>=flow.events.size()||*reset==point||!dominance->Dominates(*reset,point)))
            groups[group].relation=FlowUnitRelation::kUnmodeled;
          const auto current=flow.BindingPresence(binding,point,FlowScopePhase::kBefore);
          if(old!=FlowUnitPresence::kActive||current!=FlowUnitPresence::kActive)
            groups[group].relation=FlowUnitRelation::kUnmodeled;
          observations.emplace_back(point,group);
          const auto component=cycles.components[point.value];
          if(!groups[group].first||component<*groups[group].first)groups[group].first=component;
        }
      };
      for(const auto& reference:flow.references){observe(reference.point,reference.binding);}
      for(const auto& definition:flow.definitions){observe(definition.point,definition.binding);}
      for(const auto& capture:flow.unit_captures){observe(capture.point,capture.binding);}
      // Groups never exchange facts. Preserve each group's previous SCC
      // and point order, including the first failing witness. Reuse a byte
      // per point across groups and clear only points visited by this group.
      std::sort(observations.begin(), observations.end(), [&](Observation a, Observation b) {
        return std::tuple{a.second, cycles.components[a.first.value], a.first} <
               std::tuple{b.second, cycles.components[b.first.value], b.first};
      });
      struct Fact { FlowPoint point; bool original, current; };
      constexpr std::uint8_t kObservation = 0x10;
      std::pmr::vector<std::uint8_t> seen(flow.events.size(), 0, &memory);
      std::pmr::vector<FlowPoint> touched(&memory);
      std::pmr::vector<Fact> pending(&memory);
      const auto add = [&](Fact fact) {
        auto& state = seen[fact.point.value];
        const auto mask = static_cast<std::uint8_t>(1U << (2 * fact.original + fact.current));
        if (state & mask) return;
        if (!state) touched.push_back(fact.point);
        state |= mask;
        pending.push_back(fact);
      };
      for (std::size_t i = 0; i < observations.size();) {
        const auto id = observations[i].second;
        auto& group = groups[id];
        do {
          const auto point = observations[i++].first;
          add({point, false, false});
          seen[point.value] |= kObservation;
        } while (i < observations.size() && observations[i].second == id);
        const auto transfer = flow.TransferForBinding(group.query.current);
        while (!pending.empty() && group.relation == FlowUnitRelation::kEquivalent) {
          const auto fact = pending.back();
          pending.pop_back();
          for(auto e=flow.events[fact.point.value].incoming;e;e=flow.edges[*e].incoming) {
            const auto& edge=flow.edges[*e];if(!reachable(edge.from))continue;
            // No prior observation can reach a strictly earlier SCC. This
            // shared index cuts first-use prefixes without one whole-graph
            // search per binding; cycles keep their full sparse reset facts.
            if(cycles.components[edge.from.value]<*group.first)continue;
            const auto& event=flow.events[edge.from.value];
            const auto old=group.query.reset?
                (edge.from==*group.query.reset?FlowUnitTransfer::kEnded:FlowUnitTransfer::kPreserved):
                (event.scope==group.query.original&&event.ResetsScopeUnit()?FlowUnitTransfer::kEnded:
                flow.scopes->Transfer(group.query.original,edge.from,edge.to));
            const auto current=transfer(edge);
            if(old==FlowUnitTransfer::kUnmodeled||current==FlowUnitTransfer::kUnmodeled) {
              group.relation=FlowUnitRelation::kUnmodeled;break;
            }
            const bool a=fact.original||old==FlowUnitTransfer::kEnded,b=fact.current||current==FlowUnitTransfer::kEnded;
            // Both have become fresh since any earlier observation. Extra empty
            // activations are unobservable for closed units, so this is a cut.
            if(a&&b)continue;
            if(seen[edge.from.value] & kObservation) {
              if(a!=b){group.relation=FlowUnitRelation::kDifferent;break;}
            } else {
              // Entry can have incoming backedges in a general checked graph.
              // The visited state set, not an entry sentinel, ends the search.
              add({edge.from,a,b});
            }
          }
        }
        pending.clear();
        for (auto point : touched) seen[point.value] = 0;
        touched.clear();
      }
      for(std::size_t i=0;i<queries.size();++i){if(selected[i])result.queries[i]=groups[*selected[i]].relation;}
    }
    return result;
  } catch(Error error){return error;}catch(const std::bad_alloc&){return Error::kResourceLimit;}
  catch(const std::length_error&){return Error::kResourceLimit;}
}
}
