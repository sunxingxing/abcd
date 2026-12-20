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
    bool project_reads, FlowValueStorage* spare, BindingWorkBuffers* buffers,
    const RecoveryFlow::BindingTransfers* transfers, FlowReadLayout reads) {
  using Error=TreeStructureError;
  try {
    RequireTree(!transfers || transfers->Matches(flow), Error::kOwnership);
    const auto transfer_for = [&](SymbolId binding) {
      return transfers ? transfers->For(binding) : flow.TransferForBinding(binding);
    };
    if (retain_actions) retain_actions->reset();
    if (retain_paths) retain_paths->reset();
    const MethodPerformanceScope performance(MethodPhase::kFlowValueStates, true);
    PhaseArena memory;
    FlowValueStates result;
    if (spare) {
      static_cast<FlowValueStorage&>(result) = std::move(*spare);
      result.Clear();
    }
    result.owner=&flow;result.topology=flow.TopologyStamp();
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
    FlowReachability::Adjacency adjacency;
    std::span<const SoleFlowEdge> parents;
    if (reached) {
      adjacency = reached->Take(flow);
      // The span stays valid through BindingPaths construction. Its owner
      // is either the local adjacency or the snapshot moved into result.
      parents = adjacency.Incoming();
      if (auto* index = std::get_if<SharedFlowTopologyIndex>(&adjacency.incoming))
        result.reachability = std::move(*index);
      else
        result.reachability = std::move(adjacency.owned_points);
    } else {
      std::pmr::vector<FlowPoint> pending(&memory);
      auto& points = std::get<FlowValueStates::Points>(result.reachability);
      if (buffers) {
        points.swap(buffers->initialization.points);
        points.clear();
      }
      points.resize(count);
      if (count) {
        RequireTree(flow.entry.value < count, Error::kTarget);
        pending.push_back(flow.entry);
        points[flow.entry.value] = 1;
      }
      while (!pending.empty()) {
        const auto point = pending.back();
        pending.pop_back();
        for (auto edge = flow.events[point.value].outgoing; edge; edge = flow.edges[*edge].outgoing) {
          const auto target = flow.edges[*edge].to;
          RequireTree(target.value < count, Error::kTarget);
          if (!points[target.value]) {
            points[target.value] = 1;
            pending.push_back(target);
          }
        }
      }
    }
    const auto reachable = result.Reachable();
    LiveBindings facts(flow.events.size(), flow.bindings.size(), &memory);
    std::pmr::vector<LiveBinding> queries(&memory);
    const auto add=[&](LiveBinding fact){if(facts.Insert(fact))queries.push_back(fact);};
    project_reads = project_reads && completion && !flow.references.empty();
    bool has_reads = false;
    const auto remaining = result.writes.Index(flow, [&](const FlowReference& reference) {
      has_reads = true;
      if (!project_reads) add({reference.point, reference.binding});
    });
    project_reads &= has_reads;
    // The reference census already visited every emitted read. An empty
    // reference stream is also complete, including on a no-read method.
    if (!project_reads && reads == FlowReadLayout::kPhysical) {
      for (std::uint32_t i = 0; i < count; ++i)
        if (flow.events[i].read) add({FlowPoint{i}, *flow.events[i].read});
    }
    const auto retire_parents = [&] {
      if (auto* owned = std::get_if<FlowReachability::Parents>(&adjacency.incoming);
          owned && buffers && owned->capacity() > buffers->initialization.incoming.capacity()) {
        owned->clear();
        buffers->initialization.incoming.swap(*owned);
      }
    };
    if (queries.empty() && !project_reads && flow.captured_inputs.empty() &&
        std::none_of(flow.definitions.begin(), flow.definitions.end(),
                     [](const auto& definition) { return definition.input.has_value(); })) {
      retire_parents();
      return result;
    }
    BindingActions actions(remaining, buffers ? &buffers->actions : nullptr,
        [&](const FlowDefinition& definition) {
          if (definition.input) add({definition.input->point, definition.input->binding});
        }, &memory);
    for (const auto& input : flow.captured_inputs) {
      RequireTree(input.value.point.value < count && input.value.binding.value < flow.bindings.size(),
                  Error::kOwnership);
      add({input.value.point, input.value.binding});
    }
    BindingPaths paths(flow, actions, reachable, parents, buffers ? &buffers->paths : nullptr,
                       std::get_if<FlowReachability::PhysicalHeads>(&adjacency.incoming));
    retire_parents();
    const auto canonical=[&](LiveBinding fact){return paths.Source(fact,true);};
    if (project_reads) {
      const auto source = [&](LiveBinding fact) {
        const auto root = canonical(fact);
        if (root == fact) return fact;
        const auto edge = flow.events[fact.point.value].incoming;
        if (!edge || flow.edges[*edge].incoming ||
            !reachable[flow.edges[*edge].from.value] ||
            transfer_for(fact.binding)(flow.edges[*edge]) != FlowUnitTransfer::kPreserved)
          return fact;
        return root;
      };
      for (std::size_t i = 0; i < flow.references.size(); ++i) {
        const auto& ref = flow.references[i];
        auto point = ref.point;
        if (ref.kind == FlowReferenceKind::kRead) {
          const auto root = source({ref.point, ref.binding});
          point = root.point;
          add(root);
        }
        // Identity projections borrow the reference points. Materialize the
        // prefix once on divergence, preserving ordinals even across writes.
        if (result.read_sources.empty()) {
          if (point == ref.point) continue;
          result.read_sources.reserve(flow.references.size());
          for (std::size_t j = 0; j < i; ++j)
            result.read_sources.push_back(flow.references[j].point);
        }
        result.read_sources.push_back(point);
      }
      // FlowBuilder validates bindings at emission. Independent inputs
      // may have physical reads with no reference or private value query.
      if (reads == FlowReadLayout::kPhysical) {
        for (const auto& event : flow.events)
          if (event.read) RequireTree(event.read->value < flow.bindings.size(), Error::kOwnership);
      }
    }
    const bool contract = project_reads;
    bool identity = true;
    while(!queries.empty()) {
      const auto query=queries.back();queries.pop_back();
      if(!reachable[query.point.value])continue;
      // A canonical point is the region root or the point immediately after
      // the last write, allocation or applicable callback on this path. It
      // resolves to itself. Process it here only on first insertion.
      const auto fact=canonical(query);
      if (fact != query) {
        // Record the forwarding even when another query owns the same root.
        identity = false;
        if (!facts.Insert(fact)) continue;
      }
      const auto transfer = transfer_for(fact.binding);
      const bool mutable_by_call = flow.bindings[fact.binding.value].MayBeChangedByUserCode();
      FlowOptionalId<FlowPoint> last;
      for(auto edge=flow.events[fact.point.value].incoming;edge;edge=flow.edges[*edge].incoming) {
        const auto& incoming=flow.edges[*edge];
        if(!reachable[incoming.from.value]||transfer(incoming)!=FlowUnitTransfer::kPreserved)continue;
        const auto definition=flow.events[incoming.from.value].definition;
        if(definition&&flow.definitions[definition->value].binding==fact.binding)continue;
        // Allocation actions are value boundaries too, but only the common
        // transfer above decides whether the unit survives an allocation.
        const auto row=actions.ActionsAt(incoming.from);
        if (std::binary_search(row.begin(), row.end(), fact.binding.value)) continue;
        if(mutable_by_call && clobbers(incoming))continue;
        // Activation of this edge implies that its predecessor was reached.
        // Within a single-parent region its incoming guard is then redundant.
        const LiveBinding prior{incoming.from,fact.binding};
        const auto source = contract && !mutable_by_call ? paths.ForwardClosed(flow, prior, transfer) : prior;
        if (last == source.point) continue;
        last = source.point;
        add(source);
      }
    }
    adjacency = {};
    decltype(queries){std::move(queries)};
    facts.Publish(result.states);
    // Unreachable queries retain themselves. The only entries inserted
    // without a queue visit are canonical roots, which resolve to themselves.
    if (identity) {
      result.identity_count = result.states.size();
    } else {
      result.canonical.reserve(result.states.size());
      for (const auto fact : result.states) result.canonical.push_back(canonical(fact).point);
    }
    if (contract) {
      result.complete_paths = paths.Complete();
      result.forwarding = std::move(paths).ReleaseReachable();
    }
    const bool retain = count > kDirectBindingFlowSize && actions.HasObservableBinding();
    if (!contract) {
      if (retain && retain_paths && paths.Complete())
        *retain_paths = std::move(paths).ReleaseComplete();
      else if (buffers)
        std::move(paths).ReleaseReachable().Retire(buffers->paths);
    }
    if (retain && retain_actions) retain_actions->emplace(std::move(actions));
    else if (buffers) std::move(actions).Retire(buffers->actions);
    return result;
  }catch(Error error){return error;}catch(const std::bad_alloc&){return Error::kResourceLimit;}
  catch(const std::length_error&){return Error::kResourceLimit;}
}
}
