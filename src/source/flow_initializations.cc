// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "flow_dominance.h"
#include "flow_initialization_cuts.h"
#include "method_performance.h"
#include "tree_checks.h"
#include "recovery_scratch.h"
#include "live_bindings.h"
#include <algorithm>
#include <tuple>
#include <limits>
#include <stdexcept>
namespace abcd::source {
namespace {
enum class InitializationOutput {kProofs,kRequestedProofs,kEquations};
template <class Visit>
void VisitInitializationDefinitions(const RecoveryFlow& flow, Visit visit) {
  for (const auto& definition : flow.definitions) {
    switch (definition.kind) {
      case FlowDefinitionKind::kRestParameter:
      case FlowDefinitionKind::kParameter:
      case FlowDefinitionKind::kCatch:
      case FlowDefinitionKind::kClassInner:
      case FlowDefinitionKind::kFunctionSelf:
        visit(definition, true);
        break;
      case FlowDefinitionKind::kUndefined:
      case FlowDefinitionKind::kInitializer:
        if (definition.declaration && definition.declaration == flow.bindings[definition.binding.value].declaration)
          visit(definition, true);
        break;
      case FlowDefinitionKind::kAssignment:
      case FlowDefinitionKind::kUpdate:
      case FlowDefinitionKind::kUndefinedStore:
        break;
      case FlowDefinitionKind::kIterationCopy:
        visit(definition, false);
        break;
    }
  }
}
void PrepareInitializationOrder(const RecoveryFlow& flow, FlowInitializationOrder& result,
    LiveBindings* generated, const RecoveryTopology* shared = nullptr) {
  result.declarations.resize(flow.bindings.size());
  VisitInitializationDefinitions(flow, [&](const FlowDefinition& definition, bool declaration) {
    if (declaration) result.declarations[definition.binding.value] = definition.point;
    if (generated) generated->Insert({definition.point, definition.binding});
  });
  if (shared) {
    result.order = FlowDominance{shared->Order(), &flow, flow.TopologyStamp()};
  } else {
    auto analyzed = AnalyzeFlowDominance(flow);
    if (const auto* error = std::get_if<TreeStructureError>(&analyzed)) throw *error;
    result.order = std::get<FlowDominance>(std::move(analyzed));
  }
  // An anchor describes placement. Completion still depends on scope and
  // loop resets, which can deactivate the same lexical unit and begin another.
  for (std::size_t i = 0; i < flow.bindings.size(); ++i) {
    const auto& binding = flow.bindings[i];
    const auto* unit = std::get_if<ScopeBindingLifetime>(&binding.lifetime);
    const auto allocation = binding.allocation ? binding.allocation : unit ? std::optional{unit->enter} : std::nullopt;
    const auto declaration = result.declarations[i];
    if (flow.BindingUnit(SymbolId{static_cast<std::uint32_t>(i)}) == FlowUnitCapability::kUnmodeled ||
        (allocation && declaration && !result.order.Dominates(*allocation, *declaration)))
      result.declarations[i].reset();
  }
}
std::variant<FlowInitializations,TreeStructureError> PrepareInitializations(
    const RecoveryFlow& flow,std::span<const LiveBinding> queries,
    InitializationOutput output, FlowInitializationProgram* equations, FlowInitializationOrder* order = nullptr,
    const RecoveryTopology* shared = nullptr) {
  try {
    PhaseArena memory;FlowInitializations result;
    LiveBindings generated(flow.events.size(), flow.bindings.size(), &memory);
    LiveBindings roots(flow.events.size(), flow.bindings.size(), &memory);
    LiveBindings facts(flow.events.size(), flow.bindings.size(), &memory);
    struct State {
      LiveBinding fact;
      FlowInitializationId id;
    };
    std::pmr::vector<State> states(&memory);
    if (order) {
      RequireTree(order->order.Matches(flow), TreeStructureError::kOwnership);
      static_cast<FlowInitializationOrder&>(result) = std::move(*order);
    } else {
      PrepareInitializationOrder(flow, result, output == InitializationOutput::kEquations ? nullptr : &generated, shared);
    }
    const auto census = !shared && output == InitializationOutput::kEquations
        ? InitializationCensus::kReachableIncoming : InitializationCensus::kNone;
    auto proof=FindFlowInitializationCertificates(flow,result.order,result.declarations,census);
    if(const auto* error=std::get_if<TreeStructureError>(&proof))throw *error;
    auto& certified=std::get<FlowInitializationCertificates>(proof);
    auto& incoming = certified.incoming;
    if (shared) incoming = shared->Incoming();
    const auto size = flow.events.size();
    const auto reached = [&](FlowPoint point) {
      return result.order.tree.nodes[point.value].begin != 0;
    };
    const auto capture_read = [&](LiveBinding fact) {
      const auto& event = flow.events[fact.point.value];
      return event.initialized_capture_read && event.read == fact.binding;
    };
    // Cuts hold on the conservative graph, so either answer is independent
    // of the subset of completions activated by the joint solver. A failed
    // cut leaves the obligation to the usual reset-aware block equations.
    const auto at_cut = [&](LiveBinding fact) -> std::optional<FlowInitializationValue> {
      RequireTree(fact.point.value < size && fact.binding.value < flow.bindings.size(),
                  TreeStructureError::kOwnership);
      if (!reached(fact.point)) return FlowInitializationValue::kInitialized;
      const auto presence = flow.BindingPresence(fact.binding, fact.point, FlowScopePhase::kAfter);
      if (presence != FlowUnitPresence::kActive && presence != FlowUnitPresence::kCompletionOnly)
        return FlowInitializationValue::kUninitialized;
      if (capture_read(fact)) return FlowInitializationValue::kInitialized;
      if (certified.clear[fact.binding.value] &&
          result.order.Dominates(*result.declarations[fact.binding.value], fact.point))
        return FlowInitializationValue::kInitialized;
      return {};
    };
    FlowInitializationProgram program;
    program.owner = &flow;
    program.topology = flow.TopologyStamp();
    program.events = size;
    program.completions = flow.edges.size();
    if (output == InitializationOutput::kEquations) {
      RequireTree(equations != nullptr, TreeStructureError::kOwnership);
      program.observations.resize(flow.references.size());
    }
    if (output == InitializationOutput::kEquations &&
        [&] {
          for (std::size_t i = 0; i < flow.references.size(); ++i) {
            const auto& reference = flow.references[i];
            const auto answer = at_cut({reference.point, reference.binding});
            if (!answer) return false;
            program.observations[i] = *answer;
          }
          return true;
        }()) {
      // Invocation-only certificates skip the graph-wide reset proof.
      // Only that path still needs a separate predecessor pass.
      if (incoming.empty()) {
        incoming.resize(size);
        for (std::uint32_t i = 0; i < flow.edges.size(); ++i) {
          const auto& edge = flow.edges[i];
          if (edge.active && reached(edge.from) && reached(edge.to)) incoming[edge.to.value].Add(i);
        }
      }
      program.reachability = FlowReachability::FromDominance(flow, result.order, std::move(incoming));
      *equations = std::move(program);
      return result;
    }
    const auto sort_completed = [&] {
      std::sort(result.completed.begin(), result.completed.end(), [&](LiveBinding left, LiveBinding right) {
        return left < right;
      });
      result.completed.erase(std::unique(result.completed.begin(), result.completed.end()), result.completed.end());
    };
    std::pmr::vector<LiveBinding> remaining_queries(&memory);
    if (output == InitializationOutput::kRequestedProofs) {
      result.completed.resize(queries.size());
      std::size_t known = 0;
      for (const auto fact : queries) {
        const auto answer = at_cut(fact);
        if (!answer) {
          remaining_queries.push_back(fact);
          continue;
        }
        if (*answer == FlowInitializationValue::kUninitialized) continue;
        result.completed[known++] = fact;
      }
      result.completed.resize(known);
      if (remaining_queries.empty()) {
        sort_completed();
        return result;
      }
      queries = remaining_queries;
    }
    if (order || output == InitializationOutput::kEquations) {
      VisitInitializationDefinitions(flow, [&](const FlowDefinition& definition, bool) {
        generated.Insert({definition.point, definition.binding});
      });
    }
    // Classical basic blocks contract straight-line control, never recovery
    // admission. Unit-context changes remain boundaries. Indexed local gen/kill
    // avoids B * instruction walks through implicit multi-binding copy clauses.
    struct BlockId {std::uint32_t value;auto operator<=>(const BlockId&)const=default;};
    struct Location {std::optional<BlockId> block;std::uint32_t offset=0;};
    struct Block {FlowPoint first,last;};
    std::pmr::vector<Location> locations(&memory);
    std::pmr::vector<Block> blocks(&memory);
    std::pmr::vector<SoleFlowEdge> outgoing(&memory);
    locations.resize(size);outgoing.resize(size);
    const bool need_incoming = incoming.empty();
    if (need_incoming) incoming.resize(size);
    for (std::uint32_t i = 0; i < flow.edges.size(); ++i) {
      const auto& edge = flow.edges[i];
      if (edge.active && reached(edge.from) && reached(edge.to)) {
        if (need_incoming) incoming[edge.to.value].Add(i);
        outgoing[edge.from.value].Add(i);
      }
    }
    const auto transition=[&](FlowPoint point) {
      if(!flow.scopes)return false;
      if(point.value<flow.scopes->events.size()&&flow.scopes->events[point.value].before!=flow.scopes->events[point.value].after)return true;
      return point.value<flow.scopes->loop_events.size()&&flow.scopes->loop_events[point.value].before!=flow.scopes->loop_events[point.value].after;
    };
    const auto linear=[&](std::uint32_t index) {
      const auto& edge = flow.edges[index];
      const auto from = edge.from, to = edge.to;
      if (!outgoing[from.value].Is(index) || !incoming[to.value].Is(index) ||
          to == flow.entry || transition(from) || transition(to)) return false;
      if(flow.scopes) {
        if(from.value<flow.scopes->events.size()&&to.value<flow.scopes->events.size()&&flow.scopes->events[from.value].after!=flow.scopes->events[to.value].before)return false;
        if(from.value<flow.scopes->loop_events.size()&&to.value<flow.scopes->loop_events.size()&&flow.scopes->loop_events[from.value].after!=flow.scopes->loop_events[to.value].before)return false;
      }
      return true;
    };
    for(std::size_t i=0;i<size;++i) {
      const FlowPoint first{static_cast<std::uint32_t>(i)};if(!reached(first))continue;
      const auto parent = incoming[i].Only();
      if (parent && linear(*parent)) continue;
      const BlockId block{static_cast<std::uint32_t>(blocks.size())};blocks.push_back({first,first});auto point=first;std::uint32_t offset=0;
      while(true) {
        RequireTree(!locations[point.value].block,TreeStructureError::kOwnership);
        locations[point.value]={block,offset++};blocks.back().last=point;
        const auto next = outgoing[point.value].Only();
        if (!next || !linear(*next)) break;
        point = flow.edges[*next].to;
      }
    }
    using BindingAction=std::tuple<SymbolId,BlockId,std::uint32_t>;
    using ScopeAction=std::tuple<ScopeId,BlockId,std::uint32_t>;
    using LoopAction=std::tuple<StmtId,BlockId,std::uint32_t>;
    std::pmr::vector<BindingAction> initializations(&memory);
    std::pmr::vector<ScopeAction> scope_resets(&memory);
    std::pmr::vector<LoopAction> loop_resets(&memory);
    // The sparse solver alone needs to know which bindings lack any
    // reachable initialization. The certificate exits above answer directly.
    std::pmr::vector<std::uint8_t> generated_reachable(&memory);
    generated_reachable.resize(flow.bindings.size());
    generated.ForEach([&](LiveBinding fact) {
      if (reached(fact.point)) {
        generated_reachable[fact.binding.value] = 1;
        const auto at = locations[fact.point.value];
        RequireTree(at.block.has_value(), TreeStructureError::kOwnership);
        initializations.emplace_back(fact.binding, *at.block, at.offset);
      }
    });
    generated.Clear();
    for(std::size_t i=0;i<size;++i) {
      const FlowPoint point{static_cast<std::uint32_t>(i)};if(!reached(point))continue;
      const auto at=locations[i];RequireTree(at.block.has_value(),TreeStructureError::kOwnership);const auto& event=flow.events[i];
      if(event.scope&&event.ResetsScopeUnit())scope_resets.emplace_back(*event.scope,*at.block,at.offset);
      if(event.loop_environment&&event.ResetsLoopUnit())loop_resets.emplace_back(*event.loop_environment,*at.block,at.offset);
    }
    const auto sorted=[&](auto& actions){std::sort(actions.begin(),actions.end(),[&](const auto& a,const auto& b){return a<b;});};
    sorted(initializations);sorted(scope_resets);sorted(loop_resets);
    const auto last=[&](const auto& actions,auto unit,Location at)->std::optional<std::uint32_t> {
      const auto key=std::tuple{unit,*at.block,at.offset};
      auto found=std::upper_bound(actions.begin(),actions.end(),key,[&](const auto& a,const auto& b){return a<b;});
      if(found==actions.begin())return {};--found;
      if(std::get<0>(*found)!=unit||std::get<1>(*found)!=*at.block)return {};return std::get<2>(*found);
    };
    const auto local=[&](LiveBinding fact,const auto& constant,const auto& dependency) {
      if(!reached(fact.point)){constant(true);return;}
      const bool initialized_capture = capture_read(fact);
      if(!initialized_capture&&!generated_reachable[fact.binding.value]){constant(false);return;}
      const auto& binding=flow.bindings[fact.binding.value];const auto at=locations[fact.point.value];
      const auto presence=flow.BindingPresence(fact.binding,fact.point,FlowScopePhase::kAfter);
      if(presence!=FlowUnitPresence::kActive&&presence!=FlowUnitPresence::kCompletionOnly){constant(false);return;}
      if(initialized_capture){constant(true);return;}
      std::optional<std::uint32_t> reset;
      if(const auto allocation=binding.allocation;allocation&&reached(*allocation)) {
        const auto site=locations[allocation->value];if(site.block==at.block&&site.offset<=at.offset)reset=site.offset;
      }
      const auto update_reset=[&](std::optional<std::uint32_t> site){if(site&&(!reset||*reset<*site))reset=site;};
      if(const auto* unit=std::get_if<ScopeBindingLifetime>(&binding.lifetime))
        update_reset(last(scope_resets,unit->scope,at));
      if(const auto* unit=std::get_if<LoopBindingLifetime>(&binding.lifetime))
        update_reset(last(loop_resets,unit->loop,at));
      const auto initialized=last(initializations,fact.binding,at);
      if(initialized&&(!reset||*initialized>=*reset)){constant(true);return;}
      if(reset){constant(false);return;}
      if(certified.clear[fact.binding.value]&&result.order.Dominates(*result.declarations[fact.binding.value],fact.point)){constant(true);return;}
      dependency(LiveBinding{blocks[at.block->value].first,fact.binding});
    };
    const auto add = [&](LiveBinding fact) {
      if (!facts.Insert(fact)) return;
      RequireTree(states.size() < std::numeric_limits<std::uint32_t>::max(), TreeStructureError::kResourceLimit);
      states.push_back({fact, {static_cast<std::uint32_t>(states.size())}});
    };
    const auto root=[&](LiveBinding fact) {
      RequireTree(fact.point.value<size&&fact.binding.value<flow.bindings.size(),TreeStructureError::kOwnership);
      if(roots.Insert(fact))local(fact,[](bool){},add);
    };
    if (output == InitializationOutput::kEquations)
      for (const auto& reference : flow.references) {
        RequireTree(reference.point.value < size && reference.binding.value < flow.bindings.size(),
                    TreeStructureError::kOwnership);
        local({reference.point, reference.binding}, [](bool) {}, add);
      }
    // The joint solver observes this program through the reference table.
    // Standalone placement proofs also query definition and transport points.
    if (output == InitializationOutput::kProofs) {
      for(const auto& reference:flow.references){root({reference.point,reference.binding});}
      for (std::size_t i = 0; i < size; ++i) {
        if (flow.events[i].read)
          root({FlowPoint{static_cast<std::uint32_t>(i)}, *flow.events[i].read});
      }
      for (const auto& definition : flow.definitions) {
        root({definition.point, definition.binding});
        if (definition.input) root({definition.input->point, definition.input->binding});
      }
    }
    for (const auto fact : queries) {
      root(fact);
    }
    // Block-entry states form an intersection lattice. Starting at true,
    // entry/reset/unknown transfer counterexamples propagate once. A reachable
    // ungrounded cycle always has such an incoming source; gen cuts are explicit.
    using ClauseInput = std::variant<FlowInitializationValue, LiveBinding>;
    struct PendingClause {
      FlowInitializationId target;
      ClauseInput input;
      FlowLink completion;
    };
    std::pmr::vector<PendingClause> pending(&memory);
    const auto literal = [](bool initialized) {
      return initialized ? FlowInitializationValue::kInitialized : FlowInitializationValue::kUninitialized;
    };
    // Discover dependencies and emit their clauses together. Distinct edges
    // between the same points can have different executable completion guards.
    for (std::size_t i = 0; i < states.size(); ++i) {
      const auto [fact, target] = states[i];
      bool predecessor = false;
      if (fact.point != flow.entry) {
        for (auto edge = flow.events[fact.point.value].incoming; edge; edge = flow.edges[*edge].incoming) {
          const auto& incoming = flow.edges[*edge];
          if (!reached(incoming.from)) continue;
          predecessor = true;
          const auto constant = [&](bool value) { pending.push_back({target, literal(value), edge}); };
          if (flow.TransferBinding(fact.binding, incoming) != FlowUnitTransfer::kPreserved) {
            constant(false);
          } else {
            local({incoming.from, fact.binding}, constant, [&](LiveBinding source) {
              pending.push_back({target, source, edge});
              add(source);
            });
          }
        }
      }
      if (!predecessor) pending.push_back({target, literal(false), std::nullopt});
    }
    facts.Clear();
    std::sort(states.begin(), states.end(), [&](const State& left, const State& right) {
      return left.fact < right.fact;
    });
    const auto find = [&](LiveBinding fact) {
      const auto position = std::lower_bound(states.begin(), states.end(), fact,
          [&](const State& state, LiveBinding key) {
            return state.fact < key;
          });
      RequireTree(position != states.end() && position->fact == fact, TreeStructureError::kOwnership);
      return position->id;
    };
    program.states = states.size();
    program.clauses.resize(pending.size());
    for (std::size_t i = 0; i < pending.size(); ++i) {
      const auto& clause = pending[i];
      const auto* value = std::get_if<FlowInitializationValue>(&clause.input);
      const FlowInitializationInput input = value ? FlowInitializationInput{*value}
          : FlowInitializationInput{find(std::get<LiveBinding>(clause.input))};
      const auto completion = clause.completion ? std::optional{*clause.completion} : std::nullopt;
      program.clauses[i] = {clause.target, input, completion};
    }
    std::pmr::vector<PendingClause>(&memory).swap(pending);
    const auto observation = [&](LiveBinding fact) {
      FlowInitializationInput input;
      local(fact, [&](bool value) { input = literal(value); },
          [&](LiveBinding source) { input = find(source); });
      return input;
    };
    if(output==InitializationOutput::kEquations) {
      for (std::size_t i = 0; i < flow.references.size(); ++i) {
        const auto& reference = flow.references[i];
        program.observations[i] = observation({reference.point, reference.binding});
      }
      std::pmr::vector<State>(&memory).swap(states);
      program.reachability = FlowReachability::FromDominance(flow, result.order, std::move(incoming));
      *equations=std::move(program);
      return result;
    }
    struct Observation { LiveBinding fact; FlowInitializationInput input; };
    std::pmr::vector<Observation> observations(&memory);
    observations.reserve(roots.Size());
    roots.ForEach([&](LiveBinding fact) { observations.push_back({fact, observation(fact)}); });
    roots.Clear();
    std::pmr::vector<State>(&memory).swap(states);
    struct Dependency {std::uint32_t target;std::optional<std::uint32_t> next;};
    std::pmr::vector<Dependency> dependencies(&memory);
    std::pmr::vector<std::optional<std::uint32_t>> heads(&memory);
    std::pmr::vector<std::uint8_t> failed(&memory);
    std::pmr::vector<std::uint32_t> rejected(&memory);
    heads.resize(program.states);failed.resize(program.states);
    const auto reject=[&](std::uint32_t id){if(!failed[id]){failed[id]=1;rejected.push_back(id);}};
    for(const auto& clause:program.clauses) {
      const auto target=clause.target.value;
      if(const auto* value=std::get_if<FlowInitializationValue>(&clause.input)) {
        if(*value==FlowInitializationValue::kUninitialized)reject(target);
      } else {
        RequireTree(dependencies.size()<std::numeric_limits<std::uint32_t>::max(),TreeStructureError::kResourceLimit);
        const auto id=std::get<FlowInitializationId>(clause.input).value;
        const auto edge=static_cast<std::uint32_t>(dependencies.size());dependencies.push_back({target,heads[id]});heads[id]=edge;
      }
    }
    while(!rejected.empty()) {
      const auto source=rejected.back();rejected.pop_back();
      for(auto edge=heads[source];edge;edge=dependencies[*edge].next){reject(dependencies[*edge].target);}
    }
    auto completed = result.completed.size();
    if (output == InitializationOutput::kRequestedProofs) {
      result.completed.resize(completed + observations.size());
    } else {
      result.completed.resize(observations.size());
    }
    for(const auto& query:observations) {
      const bool initialized=std::holds_alternative<FlowInitializationValue>(query.input)?
          std::get<FlowInitializationValue>(query.input)==FlowInitializationValue::kInitialized:
          !failed[std::get<FlowInitializationId>(query.input).value];
      if(initialized)result.completed[completed++]=query.fact;
    }
    result.completed.resize(completed);
    if (output == InitializationOutput::kRequestedProofs) sort_completed();
    return result;
  } catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
}  // namespace
std::variant<FlowInitializations,TreeStructureError> AnalyzeFlowInitializations(
    const RecoveryFlow& flow) {
  return PrepareInitializations(flow,{},InitializationOutput::kProofs,nullptr);
}
std::variant<FlowInitializations,TreeStructureError> AnalyzeFlowInitializations(
    const RecoveryFlow& flow,std::span<const LiveBinding> queries) {
  return PrepareInitializations(flow,queries,InitializationOutput::kProofs,nullptr);
}
std::variant<FlowInitializationOrder, TreeStructureError> AnalyzeFlowInitializationOrder(
    const RecoveryFlow& flow) {
  try {
    FlowInitializationOrder result;
    PrepareInitializationOrder(flow, result, nullptr);
    return result;
  } catch (TreeStructureError error) { return error; }
  catch (const std::bad_alloc&) { return TreeStructureError::kResourceLimit; }
  catch (const std::length_error&) { return TreeStructureError::kResourceLimit; }
}
std::variant<FlowInitializations, TreeStructureError> AnalyzeFlowInitializations(
    const RecoveryFlow& flow, std::span<const LiveBinding> queries, FlowInitializationOrder&& order) {
  return PrepareInitializations(flow, queries, InitializationOutput::kProofs, nullptr, &order);
}
std::variant<FlowInitializations, TreeStructureError> AnalyzeFlowInitializationQueries(
    const RecoveryFlow& flow, std::span<const LiveBinding> queries, FlowInitializationOrder&& order) {
  return PrepareInitializations(flow, queries, InitializationOutput::kRequestedProofs, nullptr, &order);
}
std::variant<FlowInitializationProgram,TreeStructureError> BuildFlowInitializationProgram(
    const RecoveryFlow& flow, std::optional<FlowInitializationOrder>* retain, RecoveryTopology* topology) {
  if (retain) retain->reset();
  const MethodPerformanceScope performance(MethodPhase::kFlowInitialization, true);
  FlowInitializationProgram result;
  if (flow.references.empty() && flow.entry.value < flow.events.size()) {
    result.owner = &flow;
    result.topology = flow.TopologyStamp();
    result.events = flow.events.size();
    result.completions = flow.edges.size();
    return result;
  }
  const auto* shared = topology && topology->Matches(flow) ? topology : nullptr;
  auto prepared=PrepareInitializations(flow,{},InitializationOutput::kEquations,&result,nullptr,shared);
  if(const auto* error=std::get_if<TreeStructureError>(&prepared))return *error;
  if (topology && !shared)
    topology->Capture(flow, std::get<FlowInitializations>(prepared).order, result.reachability);
  if (retain) retain->emplace(std::get<FlowInitializations>(std::move(prepared)));
  return result;
}
}  // namespace abcd::source
