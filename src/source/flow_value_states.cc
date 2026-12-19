// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "method_performance.h"
#include "flow_value_states.h"
#include "binding_paths.h"
#include "live_bindings.h"
#include <algorithm>
#include <limits>
#include <stdexcept>
namespace abcd::source {
void FlowWrites::Observe(const FlowReference& reference, std::size_t events) {
  if (reference.point.value >= events) { unique_ = false; return; }
  if (reference.kind != FlowReferenceKind::kWrite) return;
  if (writes_.empty()) writes_.resize(events);
  auto& slot = writes_[reference.point.value];
  if (slot && *slot != reference.binding) { unique_ = false; return; }
  slot = reference.binding;
}

std::variant<FlowValueStates,TreeStructureError> BuildFlowValueStates(
    const RecoveryFlow& flow, FlowReachability* reached, const FunctionTree* tree, const FlowEffectInput* completion,
    std::optional<BindingActions>* retain_actions, std::optional<BindingPathIndex>* retain_paths,
    bool project_reads) {
  using Error=TreeStructureError;
  try {
    if (retain_actions) retain_actions->reset();
    if (retain_paths) retain_paths->reset();
    const MethodPerformanceScope performance(MethodPhase::kFlowValueStates, true);
    PhaseArena memory;
    FlowValueStates result;result.owner=&flow;result.topology=flow.TopologyStamp();
    result.tree=tree; result.completion=completion;
    const auto count=flow.events.size();
    RequireTree(!completion || (tree && completion->evaluations.size()==tree->expressions.size()),Error::kOwnership);
    // A callback contributes the entire language domain and invalidates
    // provenance on its own executable edge. No older value can widen either.
    // Keep the predecessor whenever operand refinement can remove this effect.
    const auto clobbers=[&](const FlowEdge& edge) {
      const auto& event=flow.events[edge.from.value];
      if(!completion || !event.MayInvokeUserCode(edge.completion) || !event.expression ||
          event.kind!=FlowEventKind::kEvaluation || event.definition || event.input) return false;
      RequireTree(event.expression->value < tree->expressions.size(), Error::kOwnership);
      // NormalValueEffects refines coercions from operands. Assignment
      // retention also depends on a solver-owned table unavailable here.
      const auto& node=tree->expressions[event.expression->value].expression;
      if(std::holds_alternative<UnaryExpr>(node)||std::holds_alternative<BinaryExpr>(node)||
          std::holds_alternative<UpdateExpr>(node)||std::holds_alternative<AssignmentExpr>(node))return false;
      const auto effects=EvaluateFlowEventEffects(flow,*tree,event,*completion,{event.read_completion,true});
      return FlowEvent::MayInvokeUserCode(edge.completion,effects.retention,effects.intrinsic);
    };
    RequireTree(count<=std::numeric_limits<std::uint32_t>::max(),Error::kResourceLimit);
    std::pmr::vector<FlowPoint> pending(&memory);
    std::vector<SoleFlowEdge> parents;
    if (reached) {
      auto adjacency = reached->Take(flow);
      result.reachable = std::move(adjacency.points);
      parents = std::move(adjacency.incoming);
    } else {
      result.reachable.resize(count);
      if (count) {
        RequireTree(flow.entry.value < count, Error::kTarget);
        pending.push_back(flow.entry);
        result.reachable[flow.entry.value] = 1;
      }
      while (!pending.empty()) {
        const auto point = pending.back();
        pending.pop_back();
        for (auto edge = flow.events[point.value].outgoing; edge; edge = flow.edges[*edge].outgoing) {
          const auto target = flow.edges[*edge].to;
          RequireTree(target.value < count, Error::kTarget);
          if (!result.reachable[target.value]) {
            result.reachable[target.value] = 1;
            pending.push_back(target);
          }
        }
      }
    }
    LiveBindings facts(flow.events.size(), flow.bindings.size(), &memory);
    std::pmr::vector<LiveBinding> queries(&memory);
    const auto add=[&](LiveBinding fact){if(facts.Insert(fact))queries.push_back(fact);};
    project_reads = project_reads && completion && !flow.references.empty();
    bool has_reads = false;
    for (const auto& reference : flow.references) {
      result.writes.Observe(reference, count);
      if (reference.kind != FlowReferenceKind::kRead) continue;
      has_reads = true;
      if (!project_reads) add({reference.point, reference.binding});
    }
    project_reads &= has_reads;
    if (!project_reads) {
      for (std::uint32_t i = 0; i < count; ++i)
        if (flow.events[i].read) add({FlowPoint{i}, *flow.events[i].read});
    }
    for(const auto& definition:flow.definitions){if(definition.input)add({definition.input->point,definition.input->binding});}
    for(const auto& input:flow.captured_inputs) {
      RequireTree(input.value.point.value<count&&input.value.binding.value<flow.bindings.size(),Error::kOwnership);
      add({input.value.point,input.value.binding});
    }
    if (queries.empty() && !project_reads) {
      return result;
    }
    BindingActions actions(flow);
    BindingPaths paths(flow,actions,result.reachable,std::move(parents));
    const auto canonical=[&](LiveBinding fact){return paths.Source(fact,true);};
    if (project_reads) {
      const auto source = [&](LiveBinding fact) {
        const auto root = canonical(fact);
        if (root == fact) return fact;
        const auto edge = flow.events[fact.point.value].incoming;
        if (!edge || flow.edges[*edge].incoming ||
            !result.reachable[flow.edges[*edge].from.value] ||
            flow.TransferBinding(fact.binding, flow.edges[*edge]) != FlowUnitTransfer::kPreserved)
          return fact;
        return root;
      };
      result.read_sources.resize(flow.references.size());
      for (std::size_t i = 0; i < flow.references.size(); ++i) {
        const auto& ref = flow.references[i];
        if (ref.kind != FlowReferenceKind::kRead) continue;
        const auto root = source({ref.point, ref.binding});
        result.read_sources[i] = root.point;
        add(root);
      }
      // The private solver reads only reference, capture and definition
      // ports. A physical read without a reference has no independent value
      // consumer. Validate its binding without materializing a shadow query.
      for (const auto& event : flow.events)
        if (event.read) RequireTree(event.read->value < flow.bindings.size(), Error::kOwnership);
    }
    const bool contract = project_reads;
    while(!queries.empty()) {
      const auto query=queries.back();queries.pop_back();
      if(!result.reachable[query.point.value])continue;
      // A canonical point is the region root or the point immediately after
      // the last write, allocation or applicable callback on this path. It
      // resolves to itself. Process it here only on first insertion.
      const auto fact=canonical(query);
      if(fact!=query&&!facts.Insert(fact))continue;
      const auto transfer = flow.TransferForBinding(fact.binding);
      FlowOptionalId<FlowPoint> last;
      for(auto edge=flow.events[fact.point.value].incoming;edge;edge=flow.edges[*edge].incoming) {
        const auto& incoming=flow.edges[*edge];
        if(!result.reachable[incoming.from.value]||transfer(incoming)!=FlowUnitTransfer::kPreserved)continue;
        const auto definition=flow.events[incoming.from.value].definition;
        if(definition&&flow.definitions[definition->value].binding==fact.binding)continue;
        // Allocation actions are value boundaries too, but only the common
        // transfer above decides whether the unit survives an allocation.
        const auto row=actions.ActionsAt(incoming.from);
        const auto action=std::lower_bound(row.begin(),row.end(),fact.binding,[&](const BindingActions::Action& a,SymbolId b) {
          return a.binding<b;
        });
        if(action!=row.end()&&action->binding==fact.binding)continue;
        if(flow.bindings[fact.binding.value].MayBeChangedByUserCode() && clobbers(incoming))continue;
        // Activation of this edge implies that its predecessor was reached.
        // Within a single-parent region its incoming guard is then redundant.
        const LiveBinding prior{incoming.from,fact.binding};
        const auto source = contract ? paths.Forward(prior) : prior;
        if (last == source.point) continue;
        last = source.point;
        add(source);
      }
    }
    decltype(pending){std::move(pending)};
    decltype(parents){std::move(parents)};
    decltype(queries){std::move(queries)};
    facts.Publish(result.states);
    result.canonical.resize(result.states.size());
    for(std::size_t i=0;i<result.states.size();++i){result.canonical[i]=canonical(result.states[i]).point;}
    if (contract) {
      result.complete_paths = paths.Complete();
      result.forwarding = std::move(paths).ReleaseReachable();
    }
    if (count > kDirectBindingFlowSize && actions.HasObservableBinding()) {
      if (!contract && retain_paths) *retain_paths = std::move(paths).ReleaseComplete();
      if (retain_actions) retain_actions->emplace(std::move(actions));
    }
    return result;
  }catch(Error error){return error;}catch(const std::bad_alloc&){return Error::kResourceLimit;}
  catch(const std::length_error&){return Error::kResourceLimit;}
}
}
