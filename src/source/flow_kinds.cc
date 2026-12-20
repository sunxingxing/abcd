// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "point_binding_index.h"
#include "method_performance.h"
#include "flow_kinds.h"
#include "flow_kind_scratch.h"
#include "recovery_projection.h"
#include "method_recovery.h"
#include "recovery_scratch.h"
#include "expression_children.h"
#include "truth_domains.h"
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <type_traits>
namespace abcd::analysis {
void MethodAnalysisContext::Recovery::Grounded::ClassifyBindings(
    source::FlowKindScratch& scratch, std::size_t expressions) {
  auto& joins = scratch.joins;
  auto& aliases = scratch.aliases;
  auto& forwards = scratch.forwards;
  // A row with only external or already resolved inputs is final on the
  // first visit. A self arc cannot supply independent support. Keep every
  // physical arm for guard activation and later proof withdrawal.
  const auto count = static_cast<std::uint32_t>(joins.size());
  bool pending = false;
  const auto vertex = [&](auto& row) {
    auto& arm = forwards[row.first];
    if (!arm.pending_origin) {
      if (!pending) {
        bindings.BeginGrowing();
        pending = true;
      }
      row.origin_or_admission = bindings.AddVertex();
      arm.pending_origin = true;
    }
    return row.origin_or_admission;
  };
  for (std::uint32_t j = 0; j < count; ++j) {
    auto& join = joins[j];
    Origin seed{};
    // A conflict among direct witnesses is absorbing. Hold the first
    // unresolved producer until another one needs a graph or the group
    // ends. Keep all physical arms for execution and proof withdrawal.
    source::FlowLink deferred;
    const auto connect = [&](std::uint32_t producer) {
      const auto target = vertex(join);
      const auto from = vertex(joins[producer]);
      bindings.Connect(from, target);
    };
    std::uint32_t last = UINT32_MAX, last_source = UINT32_MAX;
    for (auto n = join.first; n < join.end; ++n) {
      const auto source_id = forwards[n].source.value;
      if (source_id == last_source) continue;
      last_source = source_id;
      const auto [id, producer] = aliases.Resolve(static_cast<std::uint32_t>(source_id - expressions));
      if (last == id) continue;
      last = id;
      if (!producer) {
        seed = seed.Join({id + 1});
        if (seed.Saturated()) break;
        continue;
      }
      if (*producer == j) continue;
      auto& input = joins[*producer];
      if (*producer < j && !forwards[input.first].pending_origin) {
        seed = seed.Join({input.origin_or_admission});
        if (seed.Saturated()) break;
        continue;
      }
      // Direct witnesses and self arms need no arcs of their own, so
      // duplicate unresolved producers can straddle either of them.
      if (deferred == producer) continue;
      if (deferred) connect(*deferred);
      deferred = producer;
    }
    if (deferred && !seed.Saturated()) connect(*deferred);
    // A prior consumer may already have reserved this vertex. It still
    // needs the saturated seed even when no incoming arc was emitted.
    if (!forwards[join.first].pending_origin) join.origin_or_admission = seed.id;
    else if (seed.id) bindings.Seed(join.origin_or_admission, seed);
  }
  if (pending) bindings.Solve();

  // No alias lookup follows this pass. Only now can mixed targets trade
  // their producer IDs for transition slots. Restore admission on all rows.
  std::uint32_t slots = 0;
  for (std::uint32_t j = 0; j < count; ++j) {
    auto& join = joins[j];
    auto& first = forwards[join.first];
    const auto origin = first.pending_origin ? bindings.Value(join.origin_or_admission).id
                                             : join.origin_or_admission;
    first.pending_origin = false;
    join.origin_or_admission = 0;
    if (!origin) continue;
    if (origin == UINT32_MAX) {
      aliases.SetMixed(forwards[join.first].target.value - expressions, slots++);
      for (auto n = join.first; n < join.end; ++n) forwards[n].mixed = true;
    } else {
      for (auto n = join.first; n < join.end; ++n) forwards[n].common = true;
    }
  }
  mixed.resize(slots);
}

const MethodAnalysisContext::Recovery::Grounded::ActiveBindings&
MethodAnalysisContext::Recovery::Grounded::CloseBindings(
    const source::FlowKindScratch& scratch, std::size_t expressions,
    std::span<const source::TruthDomains> truths) {
  if (!active_bindings) active_bindings = MakeRecoveryIndex<ActiveBindings>(mixed.get_allocator().resource());
  auto& graph = *active_bindings;
  graph.Begin(mixed.size());
  // Dense mixed slots are shared with the local transition table. Only
  // admitted mixed-to-mixed copies form equations. Every other producer
  // is a boundary input, already filtered by execution and original caps.
  for (const auto& group : scratch.joins) {
    const auto& arm = scratch.forwards[group.first];
    if (!arm.mixed) continue;
    const auto id = arm.target.value;
    const auto fact = id - expressions;
    const auto from = scratch.aliases.JoinSlot(fact);
    const auto kinds = scratch.work_values[id];
    if (!kinds.IsEmpty()) graph.Seed(from, {{kinds, truths[id]}});
    for (auto item = scratch.forward_heads[fact]; item;) {
      const auto& user = scratch.forwards[*item];
      if (user.mixed) graph.Connect(from, scratch.aliases.JoinSlot(user.target.value - expressions));
      item = user.next;
    }
  }
  graph.Solve();
  return graph;
}

const MethodAnalysisContext::Recovery::Grounded::ActiveJoins&
MethodAnalysisContext::Recovery::Grounded::CloseActive(
    const source::FlowKindScratch& scratch, const source::FlowInitializationProgram& program) {
  if (!active) active = MakeRecoveryIndex<ActiveJoins>(mixed.get_allocator().resource());
  const auto& states = scratch.initialization_states;
  active->Begin(states.size());
  // Current values are witnessed lower bounds, including contributions
  // sampled at activation. Never feed the previous solution back as a seed.
  // The intrusive lists contain only active identities. Dormant guards
  // still own their completion fields and must never enter this traversal.
  for (std::uint32_t i = 0; i < states.size(); ++i) {
    const auto bits = static_cast<std::uint8_t>(states[i]);
    if (bits) active->Seed(i, {bits});
    for (auto item = scratch.initialization_heads[i]; item;) {
      const auto& row = program.clauses[*item];
      active->Connect(i, row.target.value);
      item = row.completion;
    }
  }
  active->Solve();
  return *active;
}
}  // namespace abcd::analysis

namespace abcd::source {
namespace {
// Only read-only clients need a separate set of guard and source links.
// Private projections reuse their clause slots and traversal indices.
struct IndependentInitialization {
  // Cold users arrive in increasing program order. A singleton needs only
  // its head. The first collision starts a suffix indexed by original ID,
  // so a literal prefix and earlier singleton rows cost no link storage.
  class Links {
   public:
    explicit Links(std::pmr::memory_resource* memory) : next_(memory) {}
    void Prepend(FlowLink& head, std::size_t index, std::size_t count) {
      const FlowLink id{index};
      if (head) {
        if (next_.empty()) {
          first_ = index;
          next_.resize(count - first_);
        }
        next_[index - first_] = head;
      }
      head = id;
    }
    FlowLink Next(std::size_t index) const {
      return index < first_ ? FlowLink{} : next_[index - first_];
    }
   private:
    std::pmr::vector<FlowLink> next_;
    std::size_t first_ = std::numeric_limits<std::size_t>::max();
  };
  explicit IndependentInitialization(std::pmr::memory_resource* memory)
      : sparse(memory), guards(memory), observers(memory), next_guard(memory), links(memory), next_observer(memory) {}
  void PrepareGuards(std::size_t edges, std::size_t clauses) {
    // Each guarded clause can touch at most one page. Retain direct
    // indexing for dense programs and small edge arenas.
    if (clauses && clauses > edges / FlowTraversal::kSparsePage) guards.resize(edges);
  }
  FlowLink Guard(std::uint32_t edge) const {
    return guards.empty() ? sparse.First(edge) : guards[edge];
  }
  FlowLink& GuardHead(std::uint32_t edge, std::size_t count) {
    return guards.empty() ? sparse.Head(edge, count) : guards[edge];
  }
  FlowTraversal::SparseHeads sparse;
  std::pmr::vector<FlowLink> guards, observers;
  Links next_guard, links, next_observer;
};
struct ValueStateView {
  LiveBindingView live_in;
  std::span<const std::uint8_t> reachable;
  std::span<const FlowPoint> canonical;
  const FlowWrites* writes = nullptr;
  std::span<const FlowPoint> read_sources{};
  const std::optional<BindingPathIndex>* forwarding = nullptr;
};
std::variant<FlowNormalKinds,TreeStructureError> SolveFlowNormalKinds(
    const FunctionTree& tree,const RecoveryFlow& flow,ValueStateView live, FlowKindScratch& scratch,
    const RecoveryExpressionInput& input,const FlowEffectInput* completion,const FlowInitializationProgram* read_only,
    const ProjectionEquations* prepared = nullptr, RecoveryFlow* publish = nullptr,
    ResultCoverage coverage = ResultCoverage::kIndependent, FlowTraversal::Replay* replay = nullptr,
    RecoveryFlow::BindingTransfers* shared_transfers = nullptr, FlowInitializationProgram* consumed = nullptr,
    SolvedEventProofs* event_proofs = nullptr) {
  const auto* initialization = consumed ? consumed : read_only;
  const MethodPerformanceScope performance(MethodPhase::kFlowNormalKinds, true);
  using K=analysis::ValueKinds;using Error=TreeStructureError;
  try {
    RequireTree(!initialization||(completion&&initialization->owner==&flow&&
        initialization->topology==flow.TopologyStamp()&&
        initialization->events==flow.events.size()&&initialization->completions==flow.edges.size()&&
        initialization->Covers(flow.references.size())),Error::kOwnership);
    // A private clause can trade its guard ID for a live link. Retire
    // the certificate first, including on any subsequent error path.
    if (consumed) consumed->owner = nullptr;
    if(completion)RequireTree(completion->evaluations.size()==tree.expressions.size()&&
        completion->normal_stores.size()==tree.expressions.size()&&
        (completion->assignments.size()==tree.expressions.size()||
          (initialization&&completion->assignments.empty()))&&completion->normal_kinds.empty()&&
        !completion->captures,Error::kOwnership);
    RequireTree(flow.original==input.original&&live.reachable.size()==flow.events.size(),Error::kOwnership);
    if(input.original)CheckOriginalFlow(tree,*input.original);
    const auto* children=input.canonical_order && input.canonical_order->MatchesTree(tree)?input.canonical_order:nullptr;
    const auto expressions=tree.expressions.size(),facts=live.live_in.size(),events=flow.events.size();
    auto* method = input.method && input.method->Matches(tree, input) ? input.method : nullptr;
    if (method) method->transfers.resize(expressions);
    RequireTree(flow.captured_inputs.size()<=std::numeric_limits<std::uint32_t>::max(),Error::kResourceLimit);
    auto& catches = scratch.catches;
    catches.Begin();
    RequireTree(flow.original_effects.empty()||flow.original_effects.size()==expressions,Error::kOwnership);
    auto& stores = scratch.stores;
    stores.clear();
    const auto store_at = [&](std::uint32_t id) -> FlowStoreState& {
      if (stores.empty()) stores.resize(expressions);
      return stores[id];
    };

    // One census in definition order. Numeric dependencies are emitted
    // later, after expression wiring, so remember just their active range.
    bool has_definition_proof = false;
    std::size_t first_update = flow.definitions.size(), update_end = 0;
    for (std::size_t i = 0; i < flow.definitions.size(); ++i) {
      const auto& definition = flow.definitions[i];
      has_definition_proof |= definition.original != nullptr || definition.original_catch != nullptr;
      if (definition.kind == FlowDefinitionKind::kCatch) {
        catches.Bind(flow, i);
      } else if (definition.kind == FlowDefinitionKind::kUpdate) {
        if (definition.write && definition.input) {
          if (!update_end) first_update = i;
          update_end = i + 1;
        }
      } else if (initialization && definition.write &&
                 (definition.kind == FlowDefinitionKind::kAssignment ||
                  definition.kind == FlowDefinitionKind::kInitializer)) {
        const auto write = definition.write->value;
        RequireTree(write < expressions && definition.point.value < events, Error::kOwnership);
        if (completion->assignments.empty()) {
          const bool inert = definition.effect == FlowWriteEffect::kInert;
          if (inert || !stores.empty())
            store_at(write).evaluation = inert ? ExpressionEvaluation::kInert : ExpressionEvaluation::kRequired;
        }
        if (flow.events[definition.point.value].carried_intrinsic) continue;
        RequireTree(definition.binding.value < flow.bindings.size(), Error::kOwnership);
        if (flow.bindings[definition.binding.value].exposure != FlowBindingExposure::kPrivate) continue;
        store_at(write).policy = definition.kind == FlowDefinitionKind::kInitializer
            ? FlowStoreState::Policy::kInitialization : FlowStoreState::Policy::kPrivateAssignment;
      }
    }
    const auto caught = catches.size();
    RequireTree(expressions<=std::numeric_limits<std::uint32_t>::max()&&
        facts<=std::numeric_limits<std::uint32_t>::max()-expressions&&
        caught<=std::numeric_limits<std::uint32_t>::max()-expressions-facts&&
        events<=std::numeric_limits<std::uint32_t>::max()-expressions-facts-caught,Error::kResourceLimit);
    using NodeId = FlowKindScratch::NodeId;
    using DependencyKind = FlowKindScratch::DependencyKind;
    using Dependency = FlowKindScratch::Dependency;
    FlowLink guard;
    bool bypass = false;
    auto& aliases = scratch.aliases;
    auto& joins = scratch.joins;
    FlowKindScratch::BindingReplay binding_replay(scratch, expressions, facts);
    using ValueOccurrence = FlowKindScratch::ValueOccurrence;
    using ActionUse = FlowKindScratch::ActionUse;
    const auto value_count=expressions+facts+caught;
    const auto initialization_count=initialization?initialization->states:0;
    RequireTree(initialization_count<=std::numeric_limits<std::uint32_t>::max()-value_count-events,Error::kResourceLimit);
    const auto event_offset=value_count+initialization_count,count=event_offset+events;
    const auto event_node=[&](FlowPoint point){return NodeId{static_cast<std::uint32_t>(event_offset+point.value)};};
    // The projection's equations stay fixed while their values and the
    // executable completions widen. Resolve aliases and overrides once for
    // dependency construction and every later worklist visit.
    std::optional<ProjectionEquations> local;
    if (!prepared) prepared = &local.emplace(tree, input, scratch);
    const auto equations = prepared->Rows();
    RequireTree(&prepared->input == &input && equations.size() == expressions, Error::kOwnership);
    scratch.Reset(count, value_count);
    auto& heads = scratch.heads;
    auto& nodes = scratch.nodes;
    FlowKindScratch::DeltaWorklist work(scratch);
    const auto catch_node = [&](std::size_t ordinal) {
      return NodeId{static_cast<std::uint32_t>(expressions + facts + ordinal)};
    };
    auto& values = FlowKindScratch::Fresh(scratch.work_values, value_count);
    auto& truths = scratch.BeginTruths(expressions, value_count);
    const auto* previous = method && initialization && method->refinement.ready &&
        method->refinement.rows.size() == expressions && method->candidate.affected.size() == expressions
        ? method->refinement.rows.data() : nullptr;
    auto& occurrences = FlowKindScratch::Fresh(scratch.occurrences, expressions);
    // VisitEquationOverride has already resolved transport, alias, literal
    // and read precedence. A binding equation stays on the read path even
    // when rebound. A numeric occurrence below supersedes a local override.
    if (method) for (const auto id : prepared->MethodOverrides()) {
      if (!std::holds_alternative<FlowBindingValue>(equations[id.value]))
        occurrences[id.value].occurrence = ValueOccurrence::kOverride;
    }
    auto& entries = FlowKindScratch::Fresh(scratch.entries);
    std::optional<RecoveryFlow::BindingTransfers> independent;
    if (!shared_transfers) independent.emplace(flow, scratch.binding_units);
    auto& transfers = shared_transfers ? *shared_transfers : *independent;
    RequireTree(transfers.Matches(flow), Error::kOwnership);
    auto& original_results = scratch.original_results;
    RequireTree(flow.original_results.empty()||(input.original&&flow.original_results.size()==input.original->operations.size()),Error::kOwnership);
    const bool indexed = method && coverage == ResultCoverage::kMethodIndex && !flow.original_results.empty();
    auto& traversal = method && replay ? method->candidate.traversal : scratch.traversal;
    if (completion) traversal.Refresh(flow, replay);
    auto* ports = indexed && completion ? &traversal : nullptr;
    analysis::MethodAnalysisContext::Recovery::OriginalGraph::CollectDomains(
        flow, expressions, original_results, method ? &method->original_graph : nullptr, indexed, ports);
    const bool has_result_proof = !original_results.empty();
    // CollectDomains always binds current result ports. The effect census
    // is needed only if neither mandatory traversal found a proof user.
    const bool provenance_required = has_definition_proof || has_result_proof ||
        std::any_of(flow.original_effects.begin(), flow.original_effects.end(),
                    [](const auto& effect) { return effect.has_value(); });
    const bool direct_results = ports && ports->IndexedResults() && provenance_required;
    // Entry domain is a type proof from the verified original SSA, not an
    // immutable value/cell identity. Mapped arguments/captures remain unknown
    // through the adapter's exposure/stable-entry contract.
    const auto add_entry = [&](std::uint32_t parameter, K domain) {
      RequireTree(parameter < tree.parameters.size(), Error::kOwnership);
      const auto binding = input.bindings.Storage(tree.parameters[parameter].symbol);
      RequireTree(binding.value < flow.bindings.size(), Error::kOwnership);
      // Parameter storage can be aliased or remapped. Only materialize
      // through the largest observed slot, never the whole local table.
      if (binding.value >= entries.size()) {
        const auto end = std::size_t{binding.value} + 1;
        if (!entries.capacity())
          entries.reserve(std::max(end, std::min(tree.parameters.size(), flow.bindings.size())));
        entries.resize(end);
      }
      entries[binding.value] = entries[binding.value].Join(domain);
      transfers.MarkOriginalEntry(binding);
    };
    if (method) {
      for (const auto& entry : method->original_graph.entries)
        add_entry(entry.parameter, entry.domain);
    } else if (input.original) for (const auto& value : input.original->values) {
      const auto* entry = std::get_if<analysis::EntryDefinition>(&value.origin);
      const auto* parameter = entry ? std::get_if<analysis::ParameterEntry>(entry) : nullptr;
      if (parameter && value.life == analysis::ValueLife::kLive) add_entry(parameter->index, value.domain);
    }
    const PointBindingIndex value_index(live.live_in, events, flow.bindings.size(),
        std::identity{}, scratch.binding_offsets);
    const auto fact_node = [&](LiveBinding key) -> std::optional<NodeId> {
      if (const auto found = value_index.Find(key))
        return NodeId{static_cast<std::uint32_t>(expressions + *found)};
      return {};
    };
    auto& captured_nodes = scratch.captured_nodes;
    captured_nodes.clear();
    captured_nodes.reserve(flow.captured_inputs.size());
    for(std::size_t i=0;i<flow.captured_inputs.size();++i) {
      const auto& input=flow.captured_inputs[i];
      RequireTree(input.action.value<events&&input.value.point.value<events&&input.value.binding.value<flow.bindings.size(),Error::kOwnership);
      const auto& action=flow.events[input.action.value];
      RequireTree(action.kind==FlowEventKind::kEvaluation&&action.input==FlowInputId{static_cast<std::uint32_t>(i)},Error::kOwnership);
      if (const auto node = fact_node({input.value.point, input.value.binding}))
        captured_nodes.emplace_back(node->value);
      else captured_nodes.emplace_back();
    }
    const auto entry_domain=[&](SymbolId binding) {
      RequireTree(binding.value<flow.bindings.size(),Error::kOwnership);
      const auto& source=flow.bindings[binding.value];
      return source.exposure==FlowBindingExposure::kPrivate||source.stable_entry;
    };
    const auto tracked_binding=[&](SymbolId binding) {
      // Value tracking is not permission to erase observable writes. Exact
      // source allocation/exit transfers identify a current scoped unit;
      // externally mutable units lose precision at actual user-code completions.
      return entry_domain(binding)||transfers.Capability(binding)==FlowUnitCapability::kCurrent;
    };
    FlowWrites local_writes;
    if (!live.writes) {
      local_writes.Index(flow, [](const FlowReference&) {});
      live.writes = &local_writes;
    }
    RequireTree(live.writes->SupportsKindSolver(), Error::kOwnership);
    // Each input is an expression edge or a sparse incoming liveness fact.
    // No read x definition relation, per-binding graph walk or layout test.

    const auto inputs=[&](const auto& constant,const auto& value_dependency,const auto& proof_invalidation, const auto& callback, const auto& settle) {
      // Validity is demanded by conditional proof consumers, not by the
      // presence of an OriginalFlow container. With no result/definition caps,
      // this dependency component has no observers. Value, initialization and
      // executable-completion equations still run in the same solver.
      const auto dependency=[&](NodeId source,NodeId target,DependencyKind kind,std::optional<FlowDefinitionId> definition) {
        if(kind!=DependencyKind::kProvenance||provenance_required)value_dependency(source,target,kind,definition);
      };
      const auto invalidate=[&](NodeId target){if(provenance_required)proof_invalidation(target);};
      // An erased raw guard contributes no source throw edge. Its exclusion
      // still depends on the held read's value and execution context. Publish
      // sparse provenance edges once, not a per-handler/per-guard graph walk.
      if(provenance_required)for(const auto& route:flow.original_exceptions) {
        if(!route)continue;
        const auto excluded_input=[&](const auto* excluded) {
          if(!excluded)return;
          RequireTree(excluded->value.value<expressions,Error::kOwnership);
          dependency(NodeId{excluded->value.value},event_node(excluded->target),DependencyKind::kProvenance,{});
          if constexpr(std::is_same_v<std::decay_t<decltype(*excluded)>,FlowExcludedNumberFailure>) {
            if(excluded->input)dependency(event_node(*excluded->input),event_node(excluded->target),DependencyKind::kProvenance,{});
          } else dependency(event_node(excluded->input),event_node(excluded->target),DependencyKind::kProvenance,{});
        };
        excluded_input(std::get_if<FlowExcludedGuardFailure>(&*route));
        excluded_input(std::get_if<FlowExcludedNumberFailure>(&*route));
      }
      // Captured operands can widen without changing a numeric result kind.
      // Wake the SAME effect equation directly; result dependencies alone
      // would keep a stale no-callback/no-throw conclusion. One sparse edge
      // per implicit input, no event-sized shadow environment or graph walk.
      if(completion)for(std::size_t i=0;i<captured_nodes.size();++i) {
        if(captured_nodes[i])dependency(NodeId{*captured_nodes[i]},event_node(flow.captured_inputs[i].action),DependencyKind::kEffects,{});
      }
      // A pending exception is an explicit join, not the normal result of the
      // throwing operation. One sparse node per catch shares value dependencies
      // with ordinary definitions; implicit failures conservatively contribute
      // Language. Cleanup precision gaps cannot invent a known payload.
      for (std::size_t root = 0; root < caught; ++root) {
        const auto target = catch_node(root);
        const auto& definition = flow.definitions[catches[root].value];
        if(!definition.catch_entry){constant(target,K::Language());invalidate(target);continue;}
        RequireTree(definition.catch_entry->value<events,Error::kOwnership);
        dependency(event_node(*definition.catch_entry),target,DependencyKind::kProvenance,{});
        bool input_seen=false;
        for(auto edge=flow.events[definition.catch_entry->value].incoming;edge;edge=flow.edges[*edge].incoming) {
          const auto& incoming=flow.edges[*edge];if(!live.reachable[incoming.from.value])continue;
          input_seen=true;const auto& source=flow.events[incoming.from.value];
          guard=completion?FlowLink(*edge):FlowLink{};
          if(incoming.completion==FlowCompletion::kThrow&&source.thrown_value) {
            RequireTree(source.thrown_value->value<expressions,Error::kOwnership);
            dependency(NodeId{source.thrown_value->value},target,DependencyKind::kValue,{});
          } else {constant(target,K::Language());invalidate(target);}
        }
        guard={};
        if(!input_seen){constant(target,K::Language());invalidate(target);}
      }
      const auto index_expression = [&](std::size_t i, bool ordered) {
        bool closed = ordered, canonical = true;
        const NodeId target{static_cast<std::uint32_t>(i)};
        const auto& equation=equations[target.value];
        // Share only unguarded arcs of the original equation. Additional
        // users and replacement operands stay in the current dependency list.
        const bool base = method && method->UsesBaseEquation(i, equation);
        occurrences[i].base_equation = base;
        const auto bind_proof = [&](ExprId child) {
          dependency(NodeId{child.value}, target, DependencyKind::kProvenance, {});
        };
        const auto replay_proofs = [&] {
          if (provenance_required && method->transfers[i].extra_proof_children)
            method->proofs.shared_children->Replay(ExprId{target.value}, bind_proof);
        };
        // Canonical postorder ensures each changed producer has already
        // invalidated this equation. No candidate guard or binding is cached.
        if (ordered && base && method->transfers[i].closed_index && !occurrences[i].dirty_input) {
          // A closed value can still lose an original proof. Restore
          // non-inline subscriptions before publishing the fixed value.
          replay_proofs();
          settle(i, true);
          return;
        }
        bool indexed_inputs = base;
        const auto retain_parent = [&](ExprId id) {
          if (!base) return false;
          return method->transfers[id.value].dependencies.Connect(ExprId{target.value});
        };
        const auto expression=[&](ExprId id, bool selected = true) {
          RequireTree(id.value<expressions,Error::kOwnership);
          // A fixed operand is already visible to expression() during the
          // initial seed. It cannot widen. Its proof can still be withdrawn.
          const auto& operand = nodes[id.value];
          closed &= !selected || operand.Settled();
          canonical &= !selected || operand.Canonical();
          const bool wakes = selected && !operand.Settled();
          if (retain_parent(id)) {
            // An operand can occur in both arms, or be the selector too.
            occurrences[id.value].wakes_parent |= wakes;
            return;
          }
          indexed_inputs = false;
          dependency(NodeId{id.value}, target,
                     wakes ? DependencyKind::kValue : DependencyKind::kProvenance, {});
        };
        if (const auto* alias = std::get_if<FlowExpressionValue>(&equation)) {
          expression(alias->expression);
        } else if (const auto* choice = std::get_if<FlowChoiceValue>(&equation)) {
          // The condition already carries proof withdrawal through its
          // value edge (or a proof-only edge if settled).
          expression(choice->condition);
          // A settled selector cannot widen during this solve. An inactive
          // producer remains a proof dependency, but is outside the value
          // fixed point. A changed selector reopens the choice next trial.
          const auto condition = choice->condition.value;
          const bool open = !nodes[condition].Settled();
          expression(choice->consequent, open || !(truths[condition] & TruthDomains::Truthy()).Empty());
          expression(choice->alternate, open || !(truths[condition] & TruthDomains::Truthy().Complement()).Empty());
        } else if (const auto* logical = std::get_if<FlowLogicalValue>(&equation)) {
          expression(logical->left);
          const auto left = logical->left.value;
          expression(logical->right, !nodes[left].Settled() ||
              !(truths[left] & LogicalRightDomains(logical->operation)).Empty());
        } else if (std::holds_alternative<UnknownFlowValue>(equation)) {
          const auto& node=tree.expressions[i].expression;
          // Only this equation's direct operands can already carry proof
          // loss. Keep them locally instead of marking the whole method.
          FlowOptionalId<ExprId> first, second;
          if (method) {
            auto& transfer = method->transfers[i];
            if (!transfer.indexed) {
              // ReadNormalValueKinds always visits all direct operands, even
              // for bottom. Preserve their order, including repeated IDs.
              analysis::MethodAnalysisContext::Recovery::Transfer row;
              const auto bind = [&](ExprId id) {
                if (!row.dependencies.first) row.dependencies.first = id;
                else {
                  RequireTree(!row.dependencies.second, Error::kOwnership);
                  row.dependencies.second = id;
                }
                return K{};
              };
              const auto initial = ReadNormalValueKinds(node, bind);
              if (const auto* unary = std::get_if<UnaryExpr>(&node); unary && unary->operation == TreeUnary::kNot) {
                bind(unary->operand);
                row.negates = true;
              }
              // Intrinsic binary operators require both inputs. Syntax
              // joins (conditional/logical) can publish a partial result.
              row.strict = row.dependencies.first && initial.IsEmpty() &&
                  (!row.dependencies.second || std::holds_alternative<BinaryExpr>(node));
              if (!row.dependencies.first) {
                row.settled.output = initial;
                if (const auto* literal = std::get_if<TreeLiteral>(&node)) {
                  if (const auto* text = std::get_if<TextId>(literal))
                    RequireTree(text->value < tree.texts.size(), Error::kOwnership);
                  row.settled.output = {initial, PrimitiveTruthDomains(*literal, tree.texts)};
                }
                row.valid = true;
              }
              row.indexed = true;
              // A parent may have been indexed before this child (an
              // earlier candidate may have replaced the child's equation).
              row.dependencies.proof_parent = transfer.dependencies.proof_parent;
              transfer = row;
            }
            first = transfer.dependencies.first;
            second = transfer.dependencies.second;
            if (first) expression(*first);
            if (second) expression(*second);
          } else {
            const auto record = [&](ExprId id) {
              expression(id);
              if (!first) first = id;
              else if (!second) second = id;
              return K{};
            };
            (void)ReadNormalValueKinds(node,record);
            if(const auto* unary=std::get_if<UnaryExpr>(&node);unary&&unary->operation==TreeUnary::kNot)
              (void)record(unary->operand);
          }
          // Direct value operands already propagate withdrawal. The other
          // syntax children are invariant across all uses of this equation.
          // Only a value operand needs to invalidate the closed value.
          // Cache extra proof-only children in syntax order, independently
          // of whether this particular candidate has a proof consumer.
          using Writer = analysis::MethodAnalysisContext::Recovery::ProofChildWriter;
          const auto scan = [&](Writer append) {
            VisitRecoveryChildren(tree, children, ExprId{target.value}, [&](ExprId id) {
              RequireTree(id.value < expressions, Error::kOwnership);
              if (first == id || second == id || retain_parent(id)) return;
              append(id);
              bind_proof(id);
            });
          };
          if (!base) {
            scan({});
          } else if (method->transfers[i].proof_children_indexed) {
            replay_proofs();
          } else {
            // The first candidate can subscribe in scan order without
            // rereading the new range. IndexProofChildren publishes only
            // after every child passes validation and registration.
            method->IndexProofChildren(ExprId{target.value}, scan);
          }
        } else {
          static_assert(std::variant_size_v<FlowValueEquation> == 6);
          RequireTree(std::holds_alternative<FlowPrimitiveReference>(equation) ||
                      std::holds_alternative<FlowBindingValue>(equation), Error::kOwnership);
        }
        if (closed) {
          settle(i, canonical);
          if (indexed_inputs && nodes[i].Canonical()) method->transfers[i].closed_index = true;
        }
      };
      const auto* order = method ? method->Order() : nullptr;
      if (!order) {
        for (std::size_t i = 0; i < expressions; ++i) index_expression(i, false);
      }
      // A result range can depend on the path reaching its evaluation. This
      // edge joins the shared invalidation graph; predicates are completion
      // dependencies, never value operands or a per-operation backward walk.
      if (provenance_required && !direct_results) {
        const auto sites = indexed ? method->original_graph.results.size() : flow.original_results.size();
        for (std::size_t n = 0; n < sites; ++n) {
          const auto& occurrence = flow.original_results[indexed ? method->original_graph.results[n].operation.value : n];
          if (!occurrence) continue;
          RequireTree(occurrence->entry.value < events && occurrence->expression.value < expressions,
                      Error::kOwnership);
          dependency(event_node(occurrence->entry),NodeId{occurrence->expression.value},DependencyKind::kProvenance,{});
        }
      }
      // Numeric updates have one captured input, a throwing conversion and a
      // success-only store. Prefix/postfix differ in value, but both normal
      // results have this numeric category. Never lend their old finite range
      // to the incremented/decremented value or query the cell after coercion.
      for (auto i = first_update; i < update_end; ++i) {
        const auto& definition = flow.definitions[i];
        if(definition.kind!=FlowDefinitionKind::kUpdate||!definition.write||!definition.input)continue;
        RequireTree(definition.write->value<expressions&&definition.input->point.value<events&&
            definition.input->binding.value<flow.bindings.size(),Error::kOwnership);
        const NodeId target{definition.write->value};
        occurrences[target.value].occurrence=ValueOccurrence::kNumeric;
        dependency(event_node(definition.point),target,DependencyKind::kProvenance,{});
        if(const auto source=fact_node({definition.input->point,definition.input->binding}))
          dependency(*source,target,DependencyKind::kNumeric,{});
        else {constant(target,K::Language());invalidate(target);}
      }
      RequireTree(live.read_sources.empty() || live.read_sources.size() == flow.references.size(), Error::kOwnership);
      for (std::size_t index = 0; index < flow.references.size(); ++index) {
        const auto& reference = flow.references[index];
        const auto* expression=std::get_if<ExprId>(&reference.site);
        if(reference.kind!=FlowReferenceKind::kRead||!expression)continue;
        RequireTree(expression->value<expressions,Error::kOwnership);
        if(!live.reachable[reference.point.value])continue;
        const auto& equation=equations[expression->value];
        const auto* read=std::get_if<FlowBindingValue>(&equation);
        if(!read)continue;
        RequireTree(read->binding==reference.binding,Error::kOwnership);
        const NodeId target{expression->value};occurrences[expression->value].occurrence=ValueOccurrence::kRead;
        const bool tracked = tracked_binding(reference.binding);
        if(tracked) {
          const auto point = live.read_sources.empty() ? reference.point : live.read_sources[index];
          if (const auto source = fact_node({point, reference.binding})) {
            if (point != reference.point) {
              guard = flow.events[reference.point.value].incoming;
              RequireTree(completion && guard && !flow.edges[*guard].incoming, Error::kOwnership);
            }
            dependency(*source, target, DependencyKind::kValue, {});
            guard = {};
            continue;
          }
        }
        // No tracked cell supplies this occurrence. Its value is the
        // language domain even before execution, but the read may still
        // throw and its consumers must still lose their original proofs.
        if (previous && previous[target.value].canonical && !method->candidate.affected[target.value] &&
            previous[target.value].kinds == K::Language() && previous[target.value].truth == TruthDomains::All() &&
            !tracked) {
          values[target.value] = previous[target.value].kinds;
          truths[target.value] = previous[target.value].truth;
          nodes[target.value].result = FlowKindScratch::NodeState::Result::kFixed;
        } else constant(target, K::Language());
        invalidate(target);
      }
      binding_replay.FinishReads();
      for(std::uint32_t i=0;i<facts;++i) {
        const auto& fact=live.live_in[i];
        const NodeId target{static_cast<std::uint32_t>(expressions+i)};
        if(!tracked_binding(fact.binding)||!live.reachable[fact.point.value]){
          constant(target,K::Language());invalidate(target);continue;
        }
        const auto& event=flow.events[fact.point.value];
        const auto transfer = transfers.For(fact.binding);
        if(!live.canonical.empty()&&live.canonical[i]!=fact.point) {
          // The sparse index proves unchanged transport, not execution. Keep
          // this query's last completion guard so an unexecuted read contributes
          // no value even when its dominating definition already completed.
          const auto source=fact_node({live.canonical[i],fact.binding});RequireTree(source.has_value(),Error::kOwnership);
          for(auto edge=event.incoming;edge;edge=flow.edges[*edge].incoming) {
            if(!live.reachable[flow.edges[*edge].from.value])continue;
            guard=completion?FlowLink(*edge):FlowLink{};
            if(transfer(flow.edges[*edge])!=FlowUnitTransfer::kPreserved){constant(target,K::Language());invalidate(target);}
            else dependency(*source,target,DependencyKind::kValue,{});
          }
          guard={};continue;
        }
        const auto start = binding_replay.Size();
        const bool mutable_by_call = flow.bindings[fact.binding.value].MayBeChangedByUserCode();
        const auto* paths = !mutable_by_call && live.forwarding && *live.forwarding
            ? &**live.forwarding : nullptr;
        std::optional<NodeId> last_source;
        FlowPoint last_point{};
        std::size_t arms = 0;
        bool copied = false;
        if(fact.point==flow.entry||!event.incoming){constant(target,K::Language());invalidate(target);}
        for(auto edge=event.incoming;edge;edge=flow.edges[*edge].incoming) {
          const auto predecessor=flow.edges[*edge].from;
          if(!live.reachable[predecessor.value])continue;
          ++arms;
          guard=completion?FlowLink(*edge):FlowLink{};
          if(transfer(flow.edges[*edge])!=FlowUnitTransfer::kPreserved){constant(target,K::Language());invalidate(target);continue;}
          const auto& prior=flow.events[predecessor.value];
          const auto definition=prior.definition;
          if(definition) {
            RequireTree(definition->value<flow.definitions.size(),Error::kOwnership);
            const auto& generated=flow.definitions[definition->value];
            if(generated.binding==fact.binding) {
              switch(generated.kind) {
                case FlowDefinitionKind::kIterationCopy:
                  copied = true;
                  if(generated.input)if(const auto source=fact_node({generated.input->point,generated.input->binding})) {
                    dependency(*source,target,DependencyKind::kValue,{});continue;
                  }
                  break;
                case FlowDefinitionKind::kUpdate:
                  if(generated.input)if(const auto source=fact_node({generated.input->point,generated.input->binding})) {
                    dependency(*source,target,DependencyKind::kNumeric,{});
                    // The same guard already withdraws the target below.
                    // The source action supplies a category, not the raw
                    // result's identity/range (especially for postfix).
                    invalidate(target);continue;
                  }
                  break;
                case FlowDefinitionKind::kAssignment:case FlowDefinitionKind::kInitializer:
                  if(generated.iteration) {
                    RequireTree(generated.iteration->value<flow.iterations.size() && flow.iterations[generated.iteration->value] && flow.iterations[generated.iteration->value]->commit==generated.point,Error::kOwnership);
                    constant(target,K::Language());dependency(event_node(generated.point),target,DependencyKind::kProvenance,{});continue;
                  }
                  if(generated.enumeration) {
                    RequireTree(generated.enumeration->statement.value<flow.enumerations.size() && flow.enumerations[generated.enumeration->statement.value] &&
                        flow.enumerations[generated.enumeration->statement.value]->key_commit==generated.point,Error::kOwnership);
                    // Do not refine to String: the pinned Ark proxy slow path
                    // does not prove that domain. The success-edge certificate
                    // gives a key identity, not an ECMA-only enumeration oracle.
                    constant(target,K::Language());
                    dependency(event_node(generated.point),target,DependencyKind::kProvenance,{});
                    continue;
                  }
                  if(generated.value){
                    RequireTree(generated.value->value<expressions,Error::kOwnership);
                    const bool constrained = generated.original || generated.original_catch;
                    dependency(NodeId{generated.value->value}, target, DependencyKind::kValue,
                               constrained ? std::optional{*definition} : std::nullopt);
                    // A definition without a raw certificate loses provenance
                    // as soon as this contribution is executable. Later losses
                    // on the commit or write cannot withdraw it a second time.
                    // Keep the value edge above, including its execution guard.
                    if (!generated.original) {
                      invalidate(target);
                      continue;
                    }
                    dependency(event_node(generated.point),target,DependencyKind::kProvenance,{});
                    const auto* proof = method && flow.original ?
                        method->proofs.Resolve(flow, generated, method->original_graph) : nullptr;
                    const auto owner = proof ? proof->control : OriginalDefinitionControl(flow,*generated.original);
                    FlowOptionalId<ExprId> predicate;
                    if (owner) {
                      const auto control = FindFlowOriginalControl(flow, *owner);
                      if (control && control->test) predicate = control->expression;
                    }
                    // All three roles share this definition, target and guard.
                    // Its value edge observes truth changes and revocation.
                    // A distinct predicate replays the stored value on truth
                    // changes and propagates its own revocation as well.
                    if (generated.write && generated.write != generated.value && predicate != *generated.write)
                      dependency(NodeId{generated.write->value}, target, DependencyKind::kProvenance, {});
                    if (predicate && *predicate != *generated.value)
                      dependency(NodeId{predicate->value}, target, DependencyKind::kControl, definition);
                    continue;}
                  break;
                case FlowDefinitionKind::kRestParameter:
                  // The source signature creates an array. The raw physical
                  // slot contains the first rest argument, a different value.
                  constant(target,NormalValueDomain{K::Defined(),TruthDomains::Truthy()});continue;
                case FlowDefinitionKind::kParameter: {
                  // Current body-cell tracking cannot lend a signature proof.
                  // Entry types and their raw dependency cone require the
                  // separate adapter certificate, including mapped/defaults.
                  const bool admitted = entry_domain(fact.binding) && fact.binding.value < entries.size() &&
                      transfers.OriginalEntry(fact.binding);
                  constant(target,admitted&&!entries[fact.binding.value].IsEmpty()?entries[fact.binding.value]:K::Language());
                  if(!admitted)invalidate(target);
                  continue;
                }
                case FlowDefinitionKind::kCatch:
                  dependency(event_node(generated.point),target,DependencyKind::kProvenance,{});
                  dependency(catch_node(catches.Ordinal(flow, *definition)), target,
                             DependencyKind::kValue, definition);
                  continue;
                case FlowDefinitionKind::kUndefined:case FlowDefinitionKind::kUndefinedStore:
                  constant(target,NormalValueDomain{K::Language(),TruthDomains::One(TruthDomain::kUndefined)});invalidate(target);continue;
                case FlowDefinitionKind::kClassInner:
                case FlowDefinitionKind::kFunctionSelf:
                  constant(target,NormalValueDomain{K::Defined(),TruthDomains::Truthy()});continue;
              }
              constant(target,K::Language());invalidate(target);continue;
            }
          }
          // The actual completion's user effects can replace exposed units.
          // Retained guards, allocation and other declarative writes cannot.
          // Successful stores above independently generate their new value.
          if(mutable_by_call) {
            if(completion) {
              callback(target, *edge);
            } else if(prior.MayInvokeUserCode(flow.edges[*edge].completion)) {
              constant(target,K::Language());invalidate(target);continue;
            }
          }
          if(live.writes->ContainsAfterDefinition(predecessor, fact.binding)){constant(target,K::Language());invalidate(target);continue;}
          LiveBinding prior_binding{predecessor, fact.binding};
          if (paths) prior_binding = paths->ForwardClosed(flow, prior_binding, transfer);
          if (!last_source || last_point != prior_binding.point) {
            last_point = prior_binding.point;
            last_source = fact_node(prior_binding);
          }
          if (const auto source = last_source) {
            bypass = prior_binding.point != predecessor;
            dependency(*source,target,DependencyKind::kValue,{});
            bypass = false;
          }
          else {constant(target,K::Language());invalidate(target);}
        }
        guard={};
        if (method && initialization && !copied && arms && fact.point != flow.entry &&
            binding_replay.Size() - start == arms && !mutable_by_call) {
          if (arms == 1) binding_replay.AliasInput();
          else binding_replay.Group(start);
        }
      }
      if (binding_replay.NeedsSolve()) {
        auto& grounded = method->EnsureGrounded();
        grounded.ClassifyBindings(scratch, expressions);
        binding_replay.Publish(grounded.mixed.size());
      } else if (!joins.empty()) {
        // The structural classification is identical. A different method
        // workspace still needs its own pure transition slots. No active
        // edge, forwarded domain or proof survived the comparison.
        const auto mixed = scratch.binding_plan.mixed;
        method->EnsureGrounded().mixed.resize(mixed);
        binding_replay.Publish(mixed);
      }
      // Value inputs (including update and binding occurrences) are now
      // complete. Install stable domains before indexing event readiness.
      if (order) {
        // Walk the verified base order once. Replacements may introduce
        // forward references or cycles. Unsettled operands keep their full
        // value edges. Unranked rows still receive all validation and edges.
        for (const auto id : method->canonical) {
          index_expression(id.value, true);
          const auto& row = method->transfers[id.value];
          // Only an earlier canonical producer can be an input to a
          // reusable cone. Unchanged proof edges still propagate withdrawal.
          if (!nodes[id.value].Canonical() && !row.settled.fixed.kinds.IsEmpty() && row.dependencies.proof_parent)
            occurrences[row.dependencies.proof_parent->value].dirty_input = true;
        }
        if (method->canonical.size() != expressions) {
          for (std::uint32_t i = 0; i < expressions; ++i)
            if (!order->Children(ExprId{i})) index_expression(i, false);
        }
      }
      // Execution context is one shared completion graph, not a backward walk
      // for each definition. Range proofs may depend on prior path predicates.
      for(std::size_t i=0;i<events;++i) {
        const auto& event=flow.events[i];
        if(event.input)RequireTree(event.input->value<flow.captured_inputs.size()&&
            flow.captured_inputs[event.input->value].action==FlowPoint{static_cast<std::uint32_t>(i)},Error::kOwnership);
        const auto target=event_node(FlowPoint{static_cast<std::uint32_t>(i)});
        if (event.expression) {
          // The result of an evaluation supplies readiness and raw-proof
          // validity. Intrinsic effects read operands, not the result kind.
          // Property phases own separate operand adapters, so keep their
          // existing result wakeups; predicates consume the result directly.
          const NodeId source{event.expression->value};
          if (completion) {
            // The action table already owns the reverse expression -> event
            // edge. Rebind it by exact point in this proposal, never by ordinal
            // from the preceding graph. A fixed value only needs withdrawal.
            if (method && source.value < flow.actions.size() &&
                flow.actions[source.value] && flow.actions[source.value]->before.value == i) {
              auto& use = occurrences[source.value];
              if (nodes[source.value].Settled()) {
                use.action = provenance_required ? ActionUse::kProof : ActionUse::kNone;
              } else {
                use.action = event.kind == FlowEventKind::kPropertyReference ? ActionUse::kEffects : ActionUse::kReadiness;
                traversal.AwaitInput(i);
              }
            } else {
              dependency(source, target, event.kind == FlowEventKind::kPropertyReference ?
                  DependencyKind::kEffects : DependencyKind::kReadiness, {});
            }
            // Operand kinds wake only an effect that reads them, and never
            // re-evaluate the committed write of a definition.
            const auto& node = tree.expressions[event.expression->value].expression;
            if (method && event.kind == FlowEventKind::kEvaluation && !event.input &&
                !event.definition && !method->intrinsics.ReadsKinds(*event.expression))
              traversal.IgnoreKindWidening(i);
            if (!event.definition && (method ? method->intrinsics.NeedsOperands(*event.expression)
                                             : NormalValueEffectsReadOperands(node)))
              VisitRecoveryChildren(tree, children, *event.expression, [&](ExprId operand) {
                // A fixed operand already withdraws the parent and its
                // evaluation. Mutable operands still notify effects directly.
                if (method && occurrences[source.value].base_equation &&
                    method->transfers[operand.value].dependencies.proof_parent == *event.expression) {
                  if (nodes[operand.value].Settled()) return;
                  // Reuse the immutable operand -> parent index and bind its
                  // action locally. Repeated operands are one readiness input.
                  if (source.value < flow.actions.size() && flow.actions[source.value] &&
                      flow.actions[source.value]->before.value == i) {
                    auto& subscribed = occurrences[operand.value];
                    if (!subscribed.wakes_effect) traversal.AwaitInput(i);
                    subscribed.wakes_effect = true;
                    return;
                  }
                }
                dependency(NodeId{operand.value}, target, DependencyKind::kEffects, {});
              });
          } else if (provenance_required) {
            dependency(source, target, DependencyKind::kProvenance, {});
          }
        }
      }
    };
    auto& dependencies = scratch.dependencies;
    auto& proofs = scratch.Proofs();
    auto* proof_routes = method && replay ? &traversal.proof_routes : nullptr;
    if (proof_routes) proof_routes->Begin(count);
    // During replay all unguarded subscriptions belong to proof_routes,
    // even if Finish later reports an empty index. Only a guarded commit
    // without a direct slot can attach a local list to its event.
    const bool indexed_proofs = proof_routes != nullptr;
    const auto may_have_local_proofs = [&](NodeId id) {
      return !indexed_proofs || (id.value >= event_offset &&
          traversal[id.value - event_offset].commit == FlowTraversal::CommitRoute::kLists);
    };
    const auto has_proof_users = [&](NodeId id) {
      return (may_have_local_proofs(id) && proofs.First(id)) || (proof_routes && proof_routes->Has(id.value));
    };
    // These lists are append-only. Links hold indices and a row reference
    // never survives the next append, so no per-element allocation is needed.
    using Constant = FlowKindScratch::Constant;
    using Invalidation = FlowKindScratch::Invalidation;
    auto& constants = FlowKindScratch::Fresh(scratch.constants);
    auto& invalidations = FlowKindScratch::Fresh(scratch.invalidations);
    // An unguarded row never needs an edge link. Chain those rows in insertion
    // order so startup need not scan the guarded contributions of every edge.
    FlowLink first_constant, last_constant, first_invalidation, last_invalidation;
    const auto append_seed = [](auto& rows, FlowLink id, FlowLink& first, FlowLink& last) {
      if (last) rows[*last].next = id;
      else first = id;
      last = id;
    };
    auto& edge_rows = scratch.EdgeRows();
    edge_rows.Begin(flow.edges.size(), facts);
    const auto input_row = [&](const FlowTraversal::Event& event, std::uint32_t edge) {
      return event.inputs ? edge_rows.Find(edge) : FlowLink{};
    };
    // Finish linking each row before requesting another one. The solve
    // consumes the resulting IDs and never grows the input column.
    const auto inputs_for = [&](std::uint32_t edge) -> FlowKindScratch::EdgeInputs& {
      const auto before = edge_rows.size();
      auto& row = edge_rows.Bind(edge);
      if (before != edge_rows.size()) traversal.RegisterInput(flow.edges[edge].from);
      return row;
    };
    // Only activated edges contribute. During one solve guards never close
    // and values only widen, so the join of contributions held back by a
    // proof suffices when that proof is withdrawn. Never carry it to a trial.
    auto& forwards = scratch.forwards;
    const bool projected = live.forwarding && live.forwarding->has_value();
    const auto forward_count = (method || projected) && completion ? facts : 0;
    const auto& forward_heads = scratch.forward_heads;
    // Values and initialization nodes have disjoint IDs in the same worklist.
    // Each releases waiting consumers exactly once, on its first non-bottom result.
    auto& executable = FlowKindScratch::Fresh(scratch.work_edges, completion ? flow.edges.size() : 0);
    auto& reached = FlowKindScratch::Fresh(scratch.work_reached, completion ? events : 0);
    std::size_t activated_edges = 0;
    const auto has_value_users = [&](NodeId id) {
      const auto& use = occurrences[id.value];
      return heads[id.value] || use.wakes_parent || use.wakes_effect || use.WakesAction();
    };
    // Only a current base equation can subscribe to its syntax parent.
    const auto proof_parent = [&](NodeId id) {
      const auto parent = method->transfers[id.value].dependencies.proof_parent;
      return parent && occurrences[parent->value].base_equation ? parent : FlowOptionalId<ExprId>{};
    };
    // Expression subscriptions are sealed before the first withdrawal.
    // Explicit users, a queued delta or a cap that actually narrowed the
    // result require the ordinary joint dispatch and its restore step.
    const auto retire_syntax = [&](NodeId id) {
      auto& state = nodes[id.value];
      if (state.queued || state.result == FlowKindScratch::NodeState::Result::kRestricted ||
          has_value_users(id) || has_proof_users(id)) return false;
      state.propagated = true;
      state.kinds_dirty = state.truth_dirty = false;
      return true;
    };
    const auto has_event_users = [&](NodeId id, const FlowTraversal::Event& event) {
      return event.active_commit || has_proof_users(id) || (id.value < heads.size() && heads[id.value]);
    };
    const auto withdraw_result = [&](std::uint32_t point, const FlowTraversal::Route* next) {
      const NodeId result{traversal.ResultUser(point)->value};
      if (work.Revoke(result)) {
        // A port can feed its own action. The sole normal or live route
        // already revokes that action when the endpoints coincide.
        // A different action or syntax parent gets its own pending
        // notification, never a recursive walk back into this chain.
        if (!retire_syntax(result)) {
          work.Enqueue(result);
        } else {
          if (occurrences[result.value].action != ActionUse::kNone) {
            const auto action = flow.actions[result.value]->before;
            if (!next || next->to != action) {
              const auto target = event_node(action);
              if (work.Revoke(target)) work.Enqueue(target);
            }
          }
          if (const auto parent = proof_parent(result)) {
            const NodeId target{parent->value};
            if (work.Revoke(target)) work.Enqueue(target);
          }
        }
      }
    };
    const auto withdraw_event = [&](NodeId id) {
      // Retire a linear chain of completed events without pushing a
      // proof-only delta for every forwarding hop. Stop at the first
      // real proof consumer. Revoke also cuts a closed execution cycle.
      for (;;) {
        const auto point = id.value - event_offset;
        if (point >= reached.size()) break;
        const auto& event = traversal[point];
        const bool ready = reached[point] && !event.missing;
        auto& state = nodes[id.value];
        if (ready && (!consumed || state.queued || !state.Settled())) break;
        if (has_event_users(id, event)) break;
        const auto routes = ready ? traversal.Out(point) : std::span<const FlowTraversal::Route>{};
        if (routes.size() > 1) break;
        if (direct_results && event.result_user) {
          if (!consumed) break;
          withdraw_result(point, routes.empty() ? nullptr : &routes.front());
        }
        // A dormant route samples the changed bit on first activation.
        if (!ready) return;
        state.propagated = true;
        if (!provenance_required || routes.empty()) return;
        id = event_node(routes.front().to);
        if (!work.Revoke(id)) return;
      }
      work.Enqueue(id);
    };
    const auto withdraw_syntax = [&](NodeId id) {
      if (occurrences[id.value].action != ActionUse::kNone) {
        const auto action = event_node(flow.actions[id.value]->before);
        if (work.Revoke(action)) withdraw_event(action);
      }
      return proof_parent(id);
    };
    const auto invalidate = [&](NodeId id) {
      if (!work.Revoke(id)) return;
      if (id.value >= event_offset) return withdraw_event(id);
      if (method && id.value < expressions) {
        while (retire_syntax(id)) {
          const auto parent = withdraw_syntax(id);
          if (!parent) return;
          id = NodeId{parent->value};
          if (!work.Revoke(id)) return;
        }
        work.Enqueue(id);
        return;
      }
      // A dormant forwarding edge samples both domain and proof on first
      // activation. With no active consumers and no suspended contribution
      // this withdrawal is already complete. Never suppress a cap replay.
      const auto fact = id.value - expressions;
      if (fact < forward_heads.size() && nodes[id.value].queued) scratch.RefreshForward(fact);
      if (fact < forward_count && (forward_heads.empty() || !forward_heads[fact]) && !heads[id.value] &&
          (!provenance_required || !has_proof_users(id)) && !scratch.Withheld(fact)) return;
      work.Enqueue(id);
    };
    const auto publish_domain=[&](NodeId id, K joined, TruthDomains joined_truth) {
      auto& value=values[id.value];auto& truth=truths[id.value];
      if(joined==value&&joined_truth==truth)return;
      auto& state = nodes[id.value];
      const auto fact = id.value - expressions;
      // Includes contributions restored by Take before it clears queued.
      if (fact < forward_heads.size() && state.queued) scratch.RefreshForward(fact);
      state.kinds_dirty |= joined != value;
      state.truth_dirty |= joined_truth != truth;
      value = joined;
      truth = joined_truth;
      // Mutable users of an early fixed seed read its domain directly.
      // Definition and control consumers are already indexed at that point.
      if (id.value < expressions ? has_value_users(id) :
          heads[id.value] || (fact < forward_heads.size() && forward_heads[fact])) work.Enqueue(id);
    };
    const auto update=[&](NodeId id,NormalValueDomain incoming) {
      publish_domain(id, values[id.value].Join(incoming.kinds), truths[id.value] | incoming.truth);
    };
    // Every contribution is normalized before publication. Join only widens
    // the permitted truth set, so reading a stored pair needs no new meet.
    const auto domain = [&](std::size_t id) {
      NormalValueDomain result;
      result.kinds = values[id];
      result.truth = truths[id];
      return result;
    };
    const auto expression=[&](NodeId target, bool apply_cap = true) {
      const auto& equation=equations[target.value];
      auto incoming=std::visit([&](const auto& value)->NormalValueDomain {
        using T=std::decay_t<decltype(value)>;
        if constexpr(std::is_same_v<T,FlowExpressionValue>)return domain(value.expression.value);
        else if constexpr(std::is_same_v<T,FlowChoiceValue>) {
          const auto control = truths[value.condition.value];
          NormalValueDomain yes, no;
          if (!(control & TruthDomains::Truthy()).Empty()) yes = domain(value.consequent.value);
          if (!(control & TruthDomains::Truthy().Complement()).Empty()) no = domain(value.alternate.value);
          return method ? method->transfers[target.value].settled.Merge(yes, no) : yes.Join(no);
        } else if constexpr(std::is_same_v<T,FlowLogicalValue>) {
          const auto left=domain(value.left.value);
          const auto right=LogicalRightDomains(value.operation);
          const auto kept=left.truth&right.Complement();NormalValueDomain result;
          if(!kept.Empty())result={left.kinds,kept};
          if ((left.truth & right).Empty()) return result;
          const auto rhs = domain(value.right.value);
          return method ? method->transfers[target.value].settled.Merge(result, rhs) : result.Join(rhs);
        }
        else if constexpr(std::is_same_v<T,FlowPrimitiveReference>) {
          RequireTree(value.primitive.value<input.bindings.primitives.size(),Error::kOwnership);
          const auto& literal=input.bindings.primitives[value.primitive.value];
          if(const auto* text=std::get_if<TextId>(&literal))RequireTree(text->value<tree.texts.size(),Error::kOwnership);
          return {PrimitiveKinds(literal),PrimitiveTruthDomains(literal,tree.texts)};
        } else if constexpr(std::is_same_v<T,FlowBindingValue>)return occurrences[target.value].occurrence==ValueOccurrence::kRead?K{}:K::Language();
        else {static_assert(std::is_same_v<T,UnknownFlowValue>);
          if(occurrences[target.value].occurrence==ValueOccurrence::kNumeric)return domain(target.value);
          const auto& node=tree.expressions[target.value].expression;
          // Reuse the uncapped answer only on exact inputs. A proposal may
          // remove a producer or narrow a domain. Never join an old answer
          // into a new one, and always reapply current provenance below.
          if (method) {
            auto& row = method->transfers[target.value];
            if (!row.dependencies.first) return row.settled.output;
            const auto left = values[row.dependencies.first->value];
            const auto right = row.dependencies.second ? values[row.dependencies.second->value] : K{};
            // A pending read or dormant edge is not a replacement for
            // a previous fixed point. Its eventual contribution rechecks
            // both inputs and the current proof before propagating a delta.
            if (row.strict && (left.IsEmpty() || (row.dependencies.second && right.IsEmpty()))) return {};
            const auto truth = row.negates ? truths[row.dependencies.first->value] : TruthDomains{};
            if (row.valid && row.settled.Matches(left, right, truth))
              return row.settled.output;
            const auto result = NormalValueKinds(node, {values.data(), expressions});
            row.settled.left = left;
            row.settled.right = right;
            row.settled.truth = truth;
            row.settled.output = result;
            if (row.negates) {
              TruthDomains inverted;
              if (!(truth & TruthDomains::Truthy()).Empty()) inverted |= TruthDomains::One(TruthDomain::kFalsy);
              if (!(truth & TruthDomains::Truthy().Complement()).Empty()) inverted |= TruthDomains::Truthy();
              row.settled.output = {result, inverted};
            }
            row.valid = true;
            return row.settled.output;
          }
          const auto kinds=NormalValueKinds(node,{values.data(),expressions});
          if(const auto* literal=std::get_if<TreeLiteral>(&node)) {
            if(const auto* text=std::get_if<TextId>(literal))RequireTree(text->value<tree.texts.size(),Error::kOwnership);
            return {kinds,PrimitiveTruthDomains(*literal,tree.texts)};
          }
          if(const auto* unary=std::get_if<UnaryExpr>(&node);unary&&unary->operation==TreeUnary::kNot) {
            const auto operand=truths[unary->operand.value];TruthDomains result;
            if(!(operand&TruthDomains::Truthy()).Empty())result|=TruthDomains::One(TruthDomain::kFalsy);
            if(!(operand&TruthDomains::Truthy().Complement()).Empty())result|=TruthDomains::Truthy();
            return {kinds,result};
          }
          return kinds;
        }
      },equation);
      // Inline results and stored results use the same operand/completion
      // validity. Operand correspondence is not a result-domain certificate.
      if (apply_cap && has_result_proof && !nodes[target.value].changed) {
        const auto original = original_results[target.value];
        if (original.IsEmpty()) return incoming;
        const auto restricted = incoming.Meet(original);
        if (restricted != incoming)
          nodes[target.value].result = FlowKindScratch::NodeState::Result::kRestricted;
        incoming = restricted;
      }
      return incoming;
    };
    const auto certify = [&](std::size_t i, bool canonical) {
      // Read and numeric occurrences have external inputs in addition to
      // expression operands. They always stay in the joint solver.
      const auto occurrence = occurrences[i].occurrence;
      if (occurrence == ValueOccurrence::kRead || occurrence == ValueOccurrence::kNumeric ||
          std::holds_alternative<FlowBindingValue>(equations[i])) return;
      canonical &= occurrence != ValueOccurrence::kOverride;
      auto& fixed = method->transfers[i].settled.fixed;
      const NodeId id{static_cast<std::uint32_t>(i)};
      const auto result = canonical && !fixed.kinds.IsEmpty() ? fixed : expression(id, false);
      if (result.kinds.IsEmpty() || result.truth.Empty()) return;
      if (has_result_proof) {
        const auto cap = original_results[i];
        if (!cap.IsEmpty() && result.Meet(cap) != result) return;
      }
      if (canonical) fixed = result;
      using Result = FlowKindScratch::NodeState::Result;
      nodes[i].result = canonical ? Result::kCanonical : Result::kFixed;
      update(id, result);
    };
    inputs([&](NodeId target,NormalValueDomain value) {
      const FlowLink id{constants.size()};
      auto& row = constants.emplace_back(Constant{target,value,{}});
      if(guard){auto& head=inputs_for(*guard).constants;row.next=head;head=id;}
      else append_seed(constants, id, first_constant, last_constant);
    },[&](NodeId source,NodeId target,DependencyKind kind,std::optional<FlowDefinitionId> definition) {
      // A settled input is already ready when its event becomes reachable.
      // Its domain cannot widen, but losing its proof must still wake users.
      if ((kind == DependencyKind::kReadiness || kind == DependencyKind::kEffects) &&
          nodes[source.value].Settled()) {
        if (!provenance_required) return;
        kind = DependencyKind::kProvenance;
      }
      // A guarded commit depends on precisely the event emitting its edge.
      // Park its proof on the edge until activation. Other proof sources
      // (e.g. the assignment expression) keep their own guard and use list.
      if (kind == DependencyKind::kProvenance &&
          (!guard || source.value == event_node(flow.edges[*guard].from).value)) {
        if (guard) {
          if (method && replay) {
            const auto slot_for = [&](std::uint32_t edge) -> FlowLink& { return inputs_for(edge).commits; };
            proofs.BindCommit(traversal, source.value - event_offset, guard, slot_for, target);
          } else proofs.Append(inputs_for(*guard).commits, target);
        } else if (proof_routes) proof_routes->Subscribe(source.value, target.value);
        else proofs.Subscribe(source, target);
        return;
      }
      // A binding read consumes the same domain and withdrawal as an
      // identity copy. It is immediately live, whereas a forwarded fact
      // first waits for its own completion. Neither needs an equation row.
      if ((method || projected) && completion && kind == DependencyKind::kValue && !definition &&
          source.value - expressions < facts &&
          ((guard && target.value - expressions < facts) ||
           (target.value < expressions && occurrences[target.value].occurrence == ValueOccurrence::kRead))) {
        auto& head = guard ? inputs_for(*guard).forwards : scratch.ForwardHead(source.value - expressions, facts);
        head = target.value < expressions ? binding_replay.AppendRead(source, target, head, bypass)
                                          : binding_replay.Append(source, target, head, bypass);
        return;
      }
      // A non-local guard may name a different event. Allocate general
      // event use lists only in that case, preserving its independent wakeup.
      if (source.value >= heads.size()) heads.resize(count);
      const auto definition_link=definition?FlowLink(definition->value):FlowLink{};
      // Repeated operand occurrences are one readiness obligation for the
      // same consumer. Merge before incrementing missing, never at dispatch.
      const auto previous_use = heads[source.value];
      if (previous_use && (kind == DependencyKind::kReadiness || kind == DependencyKind::kEffects)) {
        const auto& last = dependencies[*previous_use];
        if (last.target.value == target.value && last.kind == kind &&
            last.edge == guard && last.definition == definition_link) return;
      }
      const FlowLink id{dependencies.size()};
      auto& row = dependencies.Append(Dependency{source,target,definition_link,heads[source.value],{},guard,kind});
      heads[source.value]=id;
      if(kind==DependencyKind::kValue||kind==DependencyKind::kNumeric) {
        RequireTree(target.value<value_count,Error::kOwnership);
        if (definition) RequireTree(target.value - expressions < facts, Error::kOwnership);
      }
      if(guard){auto& head=inputs_for(*guard).dependencies;row.guarded_next=head;head=id;}
      if (kind == DependencyKind::kEffects || kind == DependencyKind::kReadiness)
        traversal.AwaitInput(target.value - event_offset);
    },[&](NodeId target) {
      const FlowLink id{invalidations.size()};
      auto& row = invalidations.emplace_back(Invalidation{target,{}});
      if(guard){auto& head=inputs_for(*guard).invalidations;row.next=head;head=id;}
      else append_seed(invalidations, id, first_invalidation, last_invalidation);
    }, [&](NodeId target, std::uint32_t edge) {
      // A callback both loses the binding proof and admits all values.
      // Keep one target per exposed fact and one effect test per completion.
      auto& head = inputs_for(edge).callbacks;
      if (!head) traversal.RegisterCallback(flow.edges[edge]);
      const FlowLink id{invalidations.size()};
      invalidations.push_back({target, head});
      head = id;
    }, certify);
    if (proof_routes && !proof_routes->Finish()) proof_routes = nullptr;
    // A raw successful-definition domain remains conditional on its entire
    // current operand/completion cone. Source edits, unknown cells and
    // unmodeled environments invalidate once and propagate on the SAME sparse
    // graph; predicates order completion but never contribute their value type.
    // Completion edits are produced by the current/trial adapter, including
    // omitted non-value actions. Reading a plan here duplicated adaptation and
    // could revive raw proofs when a caller retained canonical value equations.
    if (provenance_required) {
      const bool boundaries = flow.statements.size() == tree.statements.size() &&
          flow.expressions.size() == expressions;
      // Preserve ascending node order. Only expressions and events can lose
      // provenance before propagation, so skip value facts and initialization.
      for (std::size_t i = 0; i < expressions; ++i) {
        if (boundaries) RequireTree(flow.expressions[i].value < events, Error::kOwnership);
        if ((boundaries && flow.events[flow.expressions[i].value].provenance != FlowProvenance::kPreserved) ||
            (std::holds_alternative<FlowBindingValue>(equations[i]) && occurrences[i].occurrence == ValueOccurrence::kUnmodeled))
          invalidate(NodeId{static_cast<std::uint32_t>(i)});
      }
      // Value-only clients without boundary evidence lose raw path precision.
      for (std::size_t i = 0; i < events; ++i) {
        if (!boundaries || flow.events[i].provenance != FlowProvenance::kPreserved)
          invalidate(event_node(FlowPoint{static_cast<std::uint32_t>(i)}));
      }
    }
    for (auto id = first_invalidation; id; id = invalidations[*id].next)
      invalidate(invalidations[*id].target);
    using InitializationState = FlowKindScratch::InitializationState;
    auto& initialized_reads = FlowKindScratch::Fresh(scratch.work_initialized, initialization ? expressions : 0);
    // Keep private read proofs beside the active completion routes until
    // publication. Standalone queries own their independent result array.
    std::vector<FlowReadCompletion> owned_reads;
    if (initialization && !publish) owned_reads.resize(events);
    const auto read_completion = [&](std::size_t point) {
      return publish ? traversal.ReadCompletion(point) : owned_reads[point];
    };
    auto& initialization_states = FlowKindScratch::Fresh(scratch.initialization_states, initialization_count);
    auto& initialization_heads = FlowKindScratch::Fresh(scratch.initialization_heads, initialization_count);
    const auto clause_count = initialization ? initialization->clauses.size() : 0;
    const bool live_subscriptions = consumed != nullptr;
    auto& guards = traversal.guards;
    if (live_subscriptions) guards.Begin(clause_count);
    std::optional<IndependentInitialization> cold;
    if (read_only) {
      cold.emplace(&scratch.arena);
      cold->PrepareGuards(flow.edges.size(), clause_count);
      cold->observers.resize(initialization_count);
    }
    const auto first_guard = [&](std::uint32_t edge) {
      if (live_subscriptions) return guards.First(edge);
      return clause_count ? cold->Guard(edge) : FlowLink{};
    };
    const auto next_guard = [&](std::size_t index) {
      return live_subscriptions ? guards.Next(index) : cold->next_guard.Next(index);
    };
    // For private candidates the guard index owns the physical edge once
    // bound. Each clause opens at most once, so its completion slot then
    // becomes the link in the active source chain. Independent queries
    // keep their guarded clauses intact and use a separate link column.
    // Live subscriptions are prepended. The consumed producer slot holds
    // the first older subscriber still waiting for this singleton.
    const auto unsampled = [&](FlowLink head) {
      const auto* cursor = std::get_if<FlowInitializationFrontier>(&initialization->clauses[*head].input);
      return cursor ? cursor->first : head;
    };
    const auto subscribe = [&](std::size_t index, FlowInitializationId source) {
      auto& head = initialization_heads[source.value];
      // Live links are unconditional once attached. Only then can two
      // different guards share an identity transfer. Each opening still
      // samples the source separately. Cold links may still be dormant.
      if (live_subscriptions && head &&
          initialization->clauses[*head].target == initialization->clauses[index].target) return;
      if (consumed) {
        auto& active = consumed->clauses[index];
        active.completion = head;
        if (head && nodes[value_count + source.value].kinds_dirty)
          active.input = FlowInitializationFrontier{unsampled(head)};
        head = FlowLink{index};
      } else {
        cold->links.Prepend(head, index, clause_count);
      }
    };
    auto& observers = traversal.observers;
    std::size_t dynamic_observations = 0;
    const auto first_observer = [&](std::uint32_t state) {
      return live_subscriptions ? observers.First(state) : cold->observers[state];
    };
    const auto next_observer = [&](std::uint32_t index) {
      return live_subscriptions ? observers.Next(index) : cold->next_observer.Next(index);
    };
    const auto reference_of = [&](std::uint32_t index) {
      return live_subscriptions ? observers.Reference(index) : index;
    };
    const auto initialization_value=[](FlowInitializationValue value) {
      return value==FlowInitializationValue::kInitialized?InitializationState::kInitialized:InitializationState::kUninitialized;
    };
    const auto initialization_input=[&](const FlowInitializationInput& value) {
      if(const auto* literal=std::get_if<FlowInitializationValue>(&value))return initialization_value(*literal);
      const auto* state = std::get_if<FlowInitializationId>(&value);
      RequireTree(state && state->value < initialization_states.size(), Error::kOwnership);
      return initialization_states[state->value];
    };
    // Seeding happens before reach(entry). Unreachable cleanup happens
    // after convergence. Only a live observation can wake an event.
    const auto write_initialization = [&](const FlowReference& reference, InitializationState state) {
      const bool initialized = state == InitializationState::kInitialized;
      if (reference.kind == FlowReferenceKind::kRead) {
        const auto proof = initialized ? FlowReadCompletion::kInitialized : FlowReadCompletion::kUnproved;
        if (publish) traversal.SetReadCompletion(reference.point.value, proof);
        else owned_reads[reference.point.value] = proof;
      }
      if(const auto* expression=std::get_if<ExprId>(&reference.site)) {
        const auto id=expression->value;initialized_reads[id]=initialized;
        if(reference.kind==FlowReferenceKind::kWrite) {
          const bool normal = method ? method->refinement.NormalStore(tree, *expression, initialized)
              : InitializedStore(tree, tree.expressions[id].expression, initialized);
          // A failed observable store is already the default unless
          // a supplied assignment seed or an earlier write says otherwise.
          if (normal || !stores.empty() || !completion->assignments.empty())
            store_at(id).Publish(normal);
        }
      }
    };
    const auto publish_initialization = [&](const FlowReference& reference, InitializationState state) {
      write_initialization(reference, state);
      // Reachability and the last missing input each check the other.
      // Proof consumers can request an earlier wakeup through invalidate().
      // An update can share its expression slot between the read and the
      // write. Always publish in order, even if the predicate is unchanged.
      // A settled event has no inactive arm or outstanding callback. Proof
      // loss still enters the queue independently through invalidate().
      if (reached[reference.point.value] && !traversal[reference.point.value].missing) {
        const auto target = event_node(reference.point);
        if (!nodes[target.value].Settled()) work.Enqueue(target);
      }
    };
    const auto publish_observers = [&](FlowLink head, InitializationState state, bool first) {
      for (auto item = head; item; item = next_observer(*item)) {
        const auto& ref = flow.references[reference_of(*item)];
        if (first) traversal.ResolveInput(ref.point.value);
        publish_initialization(ref, state);
      }
    };
    // Verify the entire current fanout before releasing even one input.
    // A write or a remapped read may share the same state with stable
    // reads and must keep the normal ordered publication semantics.
    const auto reusable_read = [&](const FlowReference& ref) {
      const auto* read = std::get_if<ExprId>(&ref.site);
      return read && read->value < expressions && ref.kind == FlowReferenceKind::kRead &&
             previous[read->value].read && !method->candidate.affected[read->value];
    };
    bool seeding = true;
    const auto update_initialization=[&](FlowInitializationId id,InitializationState value) {
      RequireTree(id.value<initialization_states.size(),Error::kOwnership);
      auto& current=initialization_states[id.value];
      const auto joined=static_cast<InitializationState>(static_cast<std::uint8_t>(current)|static_cast<std::uint8_t>(value));
      if (current == joined) return;
      current = joined;
      const NodeId node{static_cast<std::uint32_t>(value_count + id.value)};
      auto& pending = nodes[node.value];
      // Observers are fixed before seeding. Future subscribers sample
      // the state on opening, even if this change has no current users.
      const auto observer = first_observer(id.value);
      const bool forward = !live_subscriptions || initialization_heads[id.value].has_value();
      if (!forward && !observer) return;
      // A live witness reestablishes the prior initialized frontier.
      // Do not inherit a guard or a state ordinal from an earlier trial.
      // A second witness can still widen the state and revoke every read.
      if (!seeding && previous && joined == InitializationState::kInitialized && observer &&
          !initialization_heads[id.value]) {
        const auto& ref = flow.references[reference_of(*observer)];
        if (reusable_read(ref)) {
          auto next = next_observer(*observer);
          if (!next) {
            traversal.ResolveInput(ref.point.value);
            pending.resolved = true;
            publish_initialization(ref, joined);
            return;
          }
          while (next && reusable_read(flow.references[reference_of(*next)]))
            next = next_observer(*next);
          if (!next) {
            pending.resolved = true;
            publish_observers(observer, joined, true);
            return;
          }
        }
      }
      // Initialization nodes have a disjoint ID range. Their domain-dirty
      // bit means a subscriber existed when the state widened. A later
      // live subscription samples the current value as it attaches. If it
      // is the first subscriber, replaying this pending wake is redundant.
      // A second widening before Take must still reach that subscriber.
      pending.kinds_dirty |= forward;
      // In this disjoint range truth_dirty denotes reference publication.
      pending.truth_dirty |= observer.has_value();
      work.Enqueue(node);
    };
    // An active clause samples the current source exactly once on opening.
    // No later widening can add anything to a saturated target. Self edges
    // can never supply the first witness, including in an unseeded cycle.
    const auto open_initialization = [&](std::size_t index) {
      const auto& clause = initialization->clauses[index];
      if (live_subscriptions && initialization_states[clause.target.value] == InitializationState::kMixed)
        return;
      update_initialization(clause.target, initialization_input(clause.input));
      if (live_subscriptions && initialization_states[clause.target.value] != InitializationState::kMixed) {
        if (const auto* source = std::get_if<FlowInitializationId>(&clause.input);
            source && *source != clause.target)
          subscribe(index, *source);
      }
    };
    if(initialization) {
      // Bind and trim before seeding. No stale reference from an earlier
      // proposal may keep a seed live. A later subscription samples it.
      const auto prefix = initialization->initialized_prefix;
      for (std::size_t i = 0; i < prefix; ++i)
        write_initialization(flow.references[i], InitializationState::kInitialized);
      for (std::size_t i = prefix; i < flow.references.size(); ++i) {
        const auto& reference = flow.references[i];
        const auto& observation = initialization->observations[i - prefix];
        if (const auto* source = std::get_if<FlowInitializationId>(&observation)) {
          RequireTree(source->value < initialization_count, Error::kOwnership);
          if (live_subscriptions) {
            observers.Observe(dynamic_observations++, source->value, i);
          } else {
            cold->next_observer.Prepend(cold->observers[source->value], i, flow.references.size());
          }
          traversal.AwaitInput(reference.point.value);
        } else write_initialization(reference, initialization_input(observation));
      }
      if (live_subscriptions) observers.Finish(dynamic_observations);
      for(std::size_t i=0;i<initialization->clauses.size();++i) {
        const auto& clause = initialization->clauses[i];
        RequireTree(clause.target.value < initialization_count, Error::kOwnership);
        if (const auto* source = std::get_if<FlowInitializationId>(&clause.input)) {
          RequireTree(source->value < initialization_count, Error::kOwnership);
          if (!live_subscriptions) subscribe(i, *source);
        } else {
          RequireTree(std::holds_alternative<FlowInitializationValue>(clause.input), Error::kOwnership);
        }
        if (clause.completion) {
          RequireTree(*clause.completion < flow.edges.size() && flow.edges[*clause.completion].active,
                      Error::kOwnership);
          traversal.RegisterInitializer(flow.edges[*clause.completion].from);
          if (live_subscriptions) guards.Bind(i, clause.completion);
          else {
            auto& head = cold->GuardHead(*clause.completion, flow.edges.size());
            cold->next_guard.Prepend(head, i, clause_count);
          }
        } else {
          if (live_subscriptions) guards.Bind(i, {});
          open_initialization(i);
        }
      }
    }
    seeding = false;
    for (auto id = first_constant; id; id = constants[*id].next)
      update(constants[*id].target, constants[*id].value);
    for (std::uint32_t i = 0; i < expressions; ++i) {
      if (nodes[i].Settled()) continue;
      // Binding reads and numeric occurrences are seeded solely by their
      // contributions. Neither has an independent expression seed.
      if (method && (occurrences[i].occurrence == ValueOccurrence::kRead ||
          (occurrences[i].occurrence == ValueOccurrence::kNumeric &&
           std::holds_alternative<UnknownFlowValue>(equations[i])))) continue;
      update(NodeId{i}, expression(NodeId{i}));
    }
    // Sparse conditional propagation: value nodes only widen, executable
    // completions only activate. An inactive edge contributes no value or
    // external mutation. Each value/operand change wakes indexed dependents;
    // readiness counters avoid rescanning variadic operands per wake-up.
    // Initialization and raw-proof validity share the same edge activation.
    // Withdrawing a raw cap restores suspended contributions even when
    // no operand has widened since the last propagation.
    const auto propagate=[&](const Dependency& dependency) {
      if(dependency.edge && !executable[*dependency.edge])return;
      if(nodes[dependency.source.value].changed)invalidate(dependency.target);
      if(dependency.kind==DependencyKind::kProvenance||dependency.kind==DependencyKind::kReadiness||
          dependency.kind==DependencyKind::kEffects||dependency.kind==DependencyKind::kControl)return;
      const auto target=dependency.target;
      // Proof withdrawal above must still cross a settled value edge.
      if (nodes[target.value].Settled()) return;
      auto incoming=dependency.kind==DependencyKind::kNumeric?NormalValueDomain{NumericValueKinds(values[dependency.source.value])}:domain(dependency.source.value);
      if(dependency.definition&&!nodes[dependency.source.value].changed&&!nodes[target.value].changed) {
        const auto& definition=flow.definitions[*dependency.definition];
        const auto suspend = [&] { scratch.Suspend(facts, target.value - expressions, incoming); };
        using ProofIndex = analysis::MethodAnalysisContext::Recovery::ProofIndex;
        ProofIndex::Row* row = nullptr;
        K original;
        if(definition.original) {
          RequireTree(input.original!=nullptr,Error::kOwnership);
          row = method ? method->proofs.Resolve(flow, definition, method->original_graph) : nullptr;
          const auto proof = ProofIndex::Evaluate(
              flow, definition, row, {truths.data(), expressions});
          switch(proof.state) {
            case FlowOriginalProofState::kPending:
            case FlowOriginalProofState::kUnreachable:
              suspend();
              return;
            case FlowOriginalProofState::kAvailable:original=proof.kinds;break;
            case FlowOriginalProofState::kUnavailable:break;
          }
        }
        if(const auto* caught=definition.original_catch) {
          row = nullptr;
          original=OriginalCatchKinds(flow,*caught);
        }
        // Intersect independent proofs, preserving both source precision
        // and monotonicity while incoming contributions are still partial.
        if (!original.IsEmpty()) {
          const auto restricted = row ? row->Restrict(incoming) : incoming.Meet(original);
          if (restricted != incoming) suspend();
          incoming = restricted;
        }
      }
      const bool read=target.value<expressions&&std::holds_alternative<FlowBindingValue>(equations[target.value]);
      update(target,target.value>=expressions||read||dependency.kind==DependencyKind::kNumeric?incoming:expression(target));
    };
    // Active edges in a one-origin component form a rooted forest:
    // first reach supplies the parent, so a backedge cannot self-support.
    // Keep the redundant subscriptions dormant until cycle grounding,
    // when a previously inactive path can introduce Language independently.
    FlowLink deferred;
    bool grounding = false;
    const auto sole_route_has_users = [&](const FlowTraversal::Event& event, std::uint32_t edge) {
      if (!event.inputs && !event.initializers) return false;
      // Independent queries can omit outgoing links. A user of one of
      // those omitted edges must not force dispatch on the visible route.
      if (traversal.CoversAllEdges()) return true;
      return input_row(event, edge) || (event.initializers && first_guard(edge));
    };
    bool can_close_bindings = method && consumed && scratch.binding_plan.mixed > 1;
    const auto close_bindings = [&] {
      can_close_bindings = false;
      const auto& closure = method->grounded->CloseBindings(scratch, expressions, truths);
      for (const auto& group : joins) {
        const auto& arm = forwards[group.first];
        if (!arm.mixed) continue;
        const auto fact = arm.target.value - expressions;
        const auto next = closure.Value(aliases.JoinSlot(fact)).value;
        publish_domain(arm.target, next.kinds, next.truth);
        if (nodes[arm.target.value].queued && forward_heads[fact])
          forwards[*forward_heads[fact]].closed_mixed = true;
      }
    };
    const auto forward = [&](const FlowKindScratch::Forward& row) {
      const auto source = row.source.value;
      const auto target = row.target.value;
      if (nodes[source].changed && !nodes[target].changed) invalidate(row.target);
      // A live identity contributes its current domain directly at bottom.
      // A private single-parent transfer has no other source until cycle
      // grounding. Afterwards the synthetic fallback must also be joined.
      // Use ordinary publication so only actual users receive a wakeup.
      if (values[source] == values[target] && truths[source] == truths[target]) return;
      if ((row.alias && !grounding) || (values[target].IsEmpty() && truths[target].Empty())) {
        publish_domain(row.target, values[source], truths[source]);
      } else if (row.mixed) {
        // Active-arm state is the join of the contributions admitted so
        // far. A deleted/dormant arm contributes nothing. Reuse a transition
        // only on its actual operands, never on a stale activation mask.
        auto& state = method->grounded->mixed[aliases.JoinSlot(target - expressions)];
        const auto next = state.Merge(domain(target), domain(source));
        publish_domain(row.target, next.kinds, next.truth);
      } else {
        update(row.target, domain(source));
      }
      // A leaf or an inactive successor needs no component solver.
      // Close at most one live transitive wave. Subsequent guard openings,
      // widening and proof loss continue through the ordinary delta queue.
      if (can_close_bindings && row.mixed && !grounding && nodes[target].queued) {
        const auto head = forward_heads[target - expressions];
        if (head && forwards[*head].mixed) close_bindings();
      }
    };
    // One-shot edge payload, shared by queued and straight-line activation.
    // Initialization guards and callbacks are dispatched outside this step.
    const auto bind_inputs = [&](NodeId source, std::uint32_t row_id) {
      const auto& state = nodes[source.value];
      auto& seeds = edge_rows[row_id];
      // Edges activate monotonically. Replay the current fact once
      // (including any previous withdrawal), then listen to changes.
      auto& dormant = seeds.forwards;
      while (dormant) {
        const auto item = dormant;
        auto& row = forwards[*item];
        dormant = row.next;
        if (row.common && !grounding) {
          auto& join = joins[aliases.JoinSlot(row.target.value - expressions)];
          if (!join.Admit()) {
            row.next = deferred;
            deferred = item;
            continue;
          }
        }
        // This activation immediately samples both the live domain and
        // the changed bit. Deferred grounding links do not get this mark.
        const bool sample = scratch.SubscribeForward(item, expressions, facts, nodes[row.source.value].queued);
        // Before this event was reachable, its elided input was at
        // bottom. Grounding gave that input the language domain,
        // even when the upstream producer had a precise value.
        // Keep forwarding later proof loss independently.
        if (row.bypass && state.resolved) update(row.target, K::Language());
        // Deferred arms attached for grounding may not have sampled yet.
        // Bypass effects above always belong to the individual guard.
        if (sample || grounding) forward(row);
      }
      // Before activation proof loss withdraws the contribution here.
      // Otherwise a sole target stays in this row until withdrawal.
      proofs.ActivateCommit(traversal, source.value - event_offset, seeds.commits,
                            source, state.changed, invalidate);
      for(auto item=seeds.dependencies;item;item=dependencies[*item].guarded_next){propagate(dependencies[*item]);}
      for (auto item = seeds.invalidations; item; item = invalidations[*item].next)
        invalidate(invalidations[*item].target);
      for (auto item = seeds.constants; item; item = constants[*item].next)
        update(constants[*item].target, constants[*item].value);
    };
    const bool inline_inputs = method && consumed;
    const auto reach = [&](FlowPoint point, bool revoke) {
      // Contract a ready straight-line segment without allocating worklist
      // slots. Inspect only the current candidate's edges. A later proof
      // withdrawal still enters the ordinary queue and crosses active edges.
      while (!reached[point.value]) {
        reached[point.value] = 1;
        const auto id = event_node(point);
        // For events, resolved records first reach after cycle grounding.
        nodes[id.value].resolved = grounding;
        const auto& event = traversal[point.value];
        if (event.missing) {
          if (revoke) invalidate(id);
          return;
        }
        const auto routes = traversal.Out(point.value);
        // All inputs are ready. Captures are published after convergence,
        // so they need no wakeup solely to materialize a value here.
        if (routes.empty() && !event.demand) {
          nodes[id.value].result = FlowKindScratch::NodeState::Result::kFixed;
          if (revoke) invalidate(id);
          return;
        }
        // Coalesce an arriving proof loss with first reach. A queued
        // event will dispatch both. A contracted event must handle its
        // result port here, before installing new guarded subscriptions.
        const bool fresh = revoke && work.Revoke(id);
        const bool changed = nodes[id.value].changed;
        if ((changed && (!consumed || nodes[id.value].queued)) || event.demand || routes.size() != 1 ||
            routes.front().completion != FlowCompletion::kNormal ||
            ((!inline_inputs || event.initializers || event.callbacks) &&
             sole_route_has_users(event, *routes.front().id)) ||
            (fresh && has_event_users(id, event))) {
          work.Enqueue(id);
          return;
        }
        if (fresh && direct_results && event.result_user) withdraw_result(point.value, &routes.front());
        executable[*routes.front().id] = 1;
        // The only route is now permanently live in this solve. Treat the
        // inline path like the queued one, including later proof loss.
        nodes[id.value].result = FlowKindScratch::NodeState::Result::kFixed;
        ++activated_edges;
        // Install the current route's subscriptions before advancing to
        // its successor. The source is already fixed, so a backedge may
        // revoke its proof but cannot re-open the same physical route.
        if (const auto row = input_row(event, *routes.front().id)) bind_inputs(id, *row);
        point = routes.front().to;
        // Only retire a withdrawal that preceded binding. A new one
        // during binding can still owe a just-installed commit its wake.
        revoke = changed && provenance_required;
        if (revoke) nodes[id.value].propagated = true;
      }
      // An already reached join or backedge is not a fresh activation.
      if (revoke) invalidate(event_node(point));
    };
    // Both resumed and newly solved completions bind their current users.
    // No edge number, suspended contribution or proof arc crosses revisions.
    const auto activate = [&](NodeId source, const FlowTraversal::Route& route, FlowLink row_id) {
      const auto edge = route.id;
      executable[*edge]=1;
      ++activated_edges;
      if (traversal[source.value - event_offset].initializers) {
        for (auto item = first_guard(*edge); item; item = next_guard(*item))
          open_initialization(*item);
      }
      // Independent queries preserve the original worklist evaluation
      // order. A projection activates the entire guard before walking
      // further, so even a contracted successor sees the new bindings.
      if (!inline_inputs) {
        reach(route.to, false);
        if (provenance_required && nodes[source.value].changed) invalidate(event_node(route.to));
      }
      if (row_id) bind_inputs(source, *row_id);
      if (inline_inputs) reach(route.to, provenance_required && nodes[source.value].changed);
    };
    // The final input can arrive after control. Use the same one-shot
    // activation as queued events, including delayed initializer guards.
    // Its publications enqueue value deltas; they never re-enter notify.
    const auto activate_normal = [&](NodeId source, const FlowTraversal::Event& event,
                                     std::span<const FlowTraversal::Route> routes) {
      if (event.demand || event.callbacks || routes.size() != 1 ||
          routes.front().completion != FlowCompletion::kNormal || executable[*routes.front().id]) return false;
      const auto& route = routes.front();
      activate(source, route, input_row(event, *route.id));
      nodes[source.value].result = FlowKindScratch::NodeState::Result::kFixed;
      return true;
    };
    // The retained row certifies an ordinary lexical GetValue, never
    // the new binding's value. An initialized read of that syntax has
    // no callback or throw regardless of its current kinds and truth.
    // Try on both readiness orders, but activate only a current route.
    const auto resume_read = [&](NodeId target) {
      const auto point = target.value - event_offset;
      const auto& event = traversal[point];
      if (!previous || !event.expression || event.resume_blocked ||
          event.expression->value >= expressions || !previous[event.expression->value].read ||
          method->candidate.affected[event.expression->value] ||
          read_completion(point) != FlowReadCompletion::kInitialized) return false;
      const auto routes = traversal.Out(point);
      const FlowTraversal::Route* normal = nullptr;
      for (const auto& route : routes) {
        if (route.completion == FlowCompletion::kThrow) continue;
        if (route.completion != FlowCompletion::kNormal || normal) return false;
        normal = &route;
      }
      if (!normal || executable[*normal->id]) return false;
      activate(target, *normal, input_row(event, *normal->id));
      if (routes.size() == 1 && !event.callbacks)
        nodes[target.value].result = FlowKindScratch::NodeState::Result::kFixed;
      return true;
    };
    const auto resume = [&](NodeId source, NodeId target) {
      if (source.value >= expressions || !previous) return false;
      const auto point = target.value - event_offset;
      const auto& event = traversal[point];
      if (event.expression != ExprId{source.value}) return false;
      if (event.kind == FlowEventKind::kRead) return resume_read(target);
      const auto& saved = previous[source.value];
      if (event.resume_blocked || saved.truth != truths[source.value] ||
          method->candidate.affected[source.value]) return false;
      // Truth and nullish guards consume only the current truth domain.
      // A later widening still notifies the ordinary event and can open
      // the other arm. Never carry over an edge identity or callback.
      if (!saved.canonical || saved.truth.Empty() || traversal[point].demand ||
          (event.kind != FlowEventKind::kTruthBranch && event.kind != FlowEventKind::kNullishBranch))
        return false;
      const auto mask = event.kind == FlowEventKind::kTruthBranch ? TruthDomains::Truthy() : TruthDomains::Nullish();
      const auto routes = traversal.Out(point);
      for (const auto& route : routes) {
        const auto type = route.completion;
        if (type != FlowCompletion::kTaken && type != FlowCompletion::kNotTaken) return false;
      }
      bool settled = true;
      for (const auto& route : routes) {
        const auto admitted = route.completion == FlowCompletion::kTaken ? mask : mask.Complement();
        if (executable[*route.id]) continue;
        if ((saved.truth & admitted).Empty()) settled = false;
        else activate(target, route, input_row(event, *route.id));
      }
      // A predicate can still lose its proof after both arms are live.
      // Only skip domain notifications, never withdrawal propagation.
      if (settled) nodes[target.value].result = FlowKindScratch::NodeState::Result::kFixed;
      return true;
    };
    if (completion) reach(flow.entry, false);
    const auto restore = [&](NodeId source) {
      // Only a cap that actually narrowed an expression or held back a
      // contribution can widen on withdrawal. Recompute before notifying
      // consumers so a proof-only delta still reaches them exactly once.
      if (nodes[source.value].result == FlowKindScratch::NodeState::Result::kRestricted)
        update(source, expression(source));
      const auto fact = source.value - expressions;
      if (fact < facts) {
        if (const auto* suspended = scratch.Withheld(fact)) update(source, *suspended);
      }
    };
    const FlowCapturedDomains captures{captured_nodes, values};
    // The buffers keep their addresses until both propagation rounds
    // finish. Each event reads the current elements through these views.
    FlowEffectInput effect_inputs{};
    if (completion) {
      effect_inputs = *completion;
      effect_inputs.normal_kinds = {values.data(), expressions};
      effect_inputs.captures = &captures;
      effect_inputs.joint_stores = initialization ? &stores : nullptr;
      effect_inputs.intrinsics = method ? &method->intrinsics : nullptr;
    }
    // Coalesce one transitive initialization wave per candidate. A leaf
    // update stays inline. Later guard openings only send their own deltas.
    // The independent solver always walks the original guarded program.
    bool can_close = live_subscriptions && method;
    const auto close_active = [&](std::uint32_t current) {
      can_close = false;
      const auto& closure = method->EnsureGrounded().CloseActive(scratch, *consumed);
      for (std::uint32_t i = 0; i < initialization_count; ++i) {
        const NodeId id{static_cast<std::uint32_t>(value_count + i)};
        auto& pending = nodes[id.value];
        // All currently subscribed transfers have now sampled this value.
        // Queued publications are still owed, even on an exact cache hit.
        pending.kinds_dirty = false;
        const auto value = static_cast<InitializationState>(closure.Value(i).bits);
        if (initialization_states[i] == value) continue;
        initialization_states[i] = value;
        if (i == current || !first_observer(i)) continue;
        pending.truth_dirty = true;
        work.Enqueue(id);
      }
    };
    const auto solve=[&] {
      while (!work.Empty()) {
        const auto [source, kinds_dirty, truth_dirty, withdraw] = work.Take(restore);
        auto& state = nodes[source.value];
        if(withdraw) {
          // Unconditional proof-only arcs are cold during value propagation.
          // Guarded arcs stay in the joint index and replay on activation.
          // A replacement, literal or binding bypasses the parent's syntax
          // equation. Its proof must then depend solely on current inputs.
          if (method && source.value < expressions) {
            if (const auto parent = withdraw_syntax(source)) invalidate(NodeId{parent->value});
          }
          // Activated guards were prepended to the old list. Keep that
          // notification order before traversing the structural suffix.
          const auto commit = completion && source.value >= event_offset
              ? traversal.ActiveCommit(source.value - event_offset) : FlowLink{};
          if (commit) {
            const auto row = edge_rows.Find(*commit);
            RequireTree(row && edge_rows[*row].commits && executable[*commit], Error::kOwnership);
            invalidate(NodeId{*edge_rows[*row].commits});
          } else if (may_have_local_proofs(source)) proofs.Withdraw(source, invalidate);
          if (proof_routes) proof_routes->Withdraw(source.value, [&](std::uint32_t target) {
            invalidate(NodeId{target});
          });
          // A value with only structural proof users is now done. Check
          // the current subscriptions, including forward references that
          // were bound before their operand became fixed.
          if (source.value < expressions && !has_value_users(source)) continue;
          if (direct_results && source.value >= event_offset) {
            if (const auto user = traversal.ResultUser(source.value - event_offset))
              invalidate(NodeId{user->value});
          }
          if(source.value>=value_count && source.value<heads.size())
            for(auto edge=heads[source.value];edge;edge=dependencies[*edge].next) {
              propagate(dependencies[*edge]);
            }
          // Fixed-graph clients have no activation loop.
          if (!completion && provenance_required && source.value >= event_offset) {
            const auto point = source.value - event_offset;
            for (auto edge = flow.events[point].outgoing; edge; edge = flow.edges[*edge].outgoing)
              invalidate(event_node(flow.edges[*edge].to));
          }
        }
        if(source.value>=event_offset) {
          if(!completion)continue;
          const auto point=source.value-event_offset;
          if (!reached[point] || traversal[point].missing) continue;
          const auto& event=traversal[point];
          // All completions and callbacks are monotone. Once every arm is
          // live and its callbacks have fired, only a withdrawal can matter.
          // The proof consumers above and the current successors still see it.
          if (state.Settled()) {
            if (withdraw && provenance_required)
              for (const auto& route : traversal.Out(point))
                invalidate(event_node(route.to));
            continue;
          }
          // A single unconditional completion may still own binding,
          // initialization or commit inputs. Consume them in the same
          // order as a fork, without preparing an effect or resuming a
          // read. A later withdrawal still visits the fixed successor.
          const auto routes = traversal.Out(point);
          if (activate_normal(source, event, routes)) continue;
          // Reachability or initialization can arrive after the value.
          // Stay on the worklist here: activate() may publish more reads.
          // An existing withdrawal must still visit all live successors.
          if (!withdraw && event.kind == FlowEventKind::kRead && resume_read(source)) continue;
          // The fixed point only observes throwable completions and callback
          // guards on exposed cells. Final source retention is computed from
          // the solved domains by RefineRecoveryFlowEffects.
          // Every wakeup evaluates the current proof and visits all outgoing
          // edges before processing another event. Only pure intrinsic
          // transitions survive, never the result of a conditional proof.
          FlowEventEffects effects;
          if(event.demand) {
            const auto& physical = flow.events[point];
            const FlowEventProof proof{
                initialization ? read_completion(point) : physical.read_completion,
                event.expression && !nodes[source.value].changed && !nodes[event.expression->value].changed};
            effects = method && event.kind == FlowEventKind::kRead && event.expression
                ? method->reads.Resolve(flow, tree, physical, effect_inputs, proof)
                : EvaluateFlowEventEffects(flow, tree, physical, effect_inputs, proof);
          }
          bool settled = true;
          for (const auto& route : routes) {
            const auto edge = route.id;
            // Reachability only grows and readiness never regresses. Thus an
            // active edge always reaches this loop on withdrawal. Retire its
            // old proof before testing new completions, including predicates.
            const bool activates = !executable[*edge];
            if (!activates && withdraw && provenance_required) invalidate(event_node(route.to));
            // The same monotone solve owns predicate values and executable
            // completions. A later widened/cap-withdrawn input wakes this
            // event and can activate its other arm; no pass guesses layout.
            if((event.kind==FlowEventKind::kTruthBranch||event.kind==FlowEventKind::kNullishBranch)&&
                (route.completion==FlowCompletion::kTaken||route.completion==FlowCompletion::kNotTaken)) {
              RequireTree(event.expression.has_value(),Error::kOwnership);
              const auto taken=event.kind==FlowEventKind::kTruthBranch?TruthDomains::Truthy():TruthDomains::Nullish();
              const auto admitted=route.completion==FlowCompletion::kTaken?taken:taken.Complement();
              if ((truths[event.expression->value] & admitted).Empty()) {
                settled = false;
                continue;
              }
            }
            if (route.completion == FlowCompletion::kThrow &&
                (event.nonthrowing_bind ||
                 (event.expression && effects.intrinsic &&
                  effects.intrinsic->exceptional == analysis::ExceptionalCompletion::kImpossible))) {
              settled = false;
              continue;
            }
            // An active edge has consumed all one-shot inputs. Only a
            // deferred callback can still need its row. Withdrawal above
            // remains independent of both activation and callback demand.
            if (!activates && !event.callbacks) continue;
            const auto row_id = input_row(event, *edge);
            if (activates) activate(source, route, row_id);
            if (!event.callbacks || !row_id) continue;
            auto& seeds = edge_rows[*row_id];
            // An executable edge can acquire a callback later as operands
            // widen. Once admitted, both updates are permanent in this solve.
            if (seeds.callbacks && FlowEvent::MayInvokeUserCode(
                    route.completion, effects.retention, effects.intrinsic)) {
              while (seeds.callbacks) {
                const auto& row = invalidations[*seeds.callbacks];
                seeds.callbacks = row.next;
                if (provenance_required) invalidate(row.target);
                update(row.target, K::Language());
              }
            }
            if (seeds.callbacks) settled = false;
          }
          if (settled) state.result = FlowKindScratch::NodeState::Result::kFixed;
          continue;
        }
        if(source.value>=value_count) {
          const auto state = static_cast<std::uint32_t>(source.value - value_count);
          const bool first = !nodes[source.value].resolved && truth_dirty;
          if (first) nodes[source.value].resolved = true;
          if (kinds_dirty) {
            auto item = initialization_heads[state];
            // The only possible further widening is Mixed. It invalidates
            // the entire sampled prefix, even across two queue dispatches.
            if (live_subscriptions && item && initialization_states[state] != InitializationState::kMixed)
              item = unsampled(item);
            while (item) {
              const auto& clause = initialization->clauses[*item];
              const auto target = clause.target.value;
              if (can_close && initialization_heads[target] &&
                  initialization_states[target] != InitializationState::kMixed &&
                  initialization_states[target] != initialization_states[state]) {
                // A live state with an observer always has truth_dirty
                // when it widens. Publish the final value once below.
                close_active(state);
                break;
              }
              const auto next = live_subscriptions ? clause.completion : cold->links.Next(*item);
              if (live_subscriptions || !clause.completion || executable[*clause.completion])
                update_initialization(clause.target, initialization_states[state]);
              item = next;
            }
          }
          if (truth_dirty) publish_observers(first_observer(state), initialization_states[state], first);
          continue;
        }
        // Fixed inputs were already read when the parent was seeded. A
        // mutable input may widen or lose a cap after activation.
        if (source.value < expressions && occurrences[source.value].wakes_parent &&
            (kinds_dirty || truth_dirty)) {
          const NodeId target{method->transfers[source.value].dependencies.proof_parent->value};
          update(target, expression(target));
        }
        const auto fact_index = source.value - expressions;
        if (fact_index < forward_count) {
          const auto first_use = forward_heads.empty() ? FlowLink{} : scratch.TakeForward(fact_index, !withdraw && !grounding);
          // Each live identity already sampled its source at activation.
          // A proof-only delta has no value to merge again. Deferred arms
          // attached for grounding may still need their first sample.
          if (withdraw && !kinds_dirty && !truth_dirty && !grounding) {
            for (auto item = first_use; item; item = forwards[*item].next)
              invalidate(forwards[*item].target);
          } else {
            for (auto item = first_use; item; item = forwards[*item].next)
              forward(forwards[*item]);
          }
          // A binding with only identity users has no missing-input
          // counters or expression action to release.
          if (!heads[source.value]) continue;
        }
        const bool first = completion && !state.resolved && !values[source.value].IsEmpty();
        if (first) state.resolved = true;
        const auto notify = [&](NodeId target, bool effects) {
          const auto point = target.value - event_offset;
          if (first) traversal.ResolveInput(point);
          // Count every newly ready input, even when the target is already
          // queued. The pending wake reads the latest domains and proofs.
          if (traversal[point].missing || !reached[point] || nodes[target.value].queued || nodes[target.value].Settled()) return;
          if (!first && !withdraw && !truth_dirty && !(effects && kinds_dirty)) return;
          if (first && inline_inputs && !traversal[point].demand &&
              activate_normal(target, traversal[point], traversal.Out(point))) return;
          if (first && resume(source, target)) return;
          const auto kind = traversal[point].kind;
          const bool predicate = kind == FlowEventKind::kTruthBranch || kind == FlowEventKind::kNullishBranch;
          if (first || (predicate && (truth_dirty || withdraw)) ||
              (traversal[point].demand && effects &&
               (withdraw || (kinds_dirty && !traversal[point].constant_kinds)))) work.Enqueue(target);
        };
        if (source.value < expressions && occurrences[source.value].WakesAction())
          notify(event_node(flow.actions[source.value]->before), occurrences[source.value].action == ActionUse::kEffects);
        if (source.value < expressions && occurrences[source.value].wakes_effect) {
          const auto parent = *method->transfers[source.value].dependencies.proof_parent;
          const auto action = event_node(flow.actions[parent.value]->before);
          if (withdraw) invalidate(action);
          notify(action, true);
        }
        for(auto edge=heads[source.value];edge;edge=dependencies[*edge].next) {
          const auto& dependency=dependencies[*edge];
          if (!withdraw) {
            if (dependency.kind == DependencyKind::kProvenance) continue;
            if (dependency.kind == DependencyKind::kNumeric && !kinds_dirty) continue;
            if (dependency.kind == DependencyKind::kControl && !truth_dirty) continue;
          }
          if(dependency.kind==DependencyKind::kEffects||dependency.kind==DependencyKind::kReadiness) {
            if(withdraw)propagate(dependency);
            notify(dependency.target, dependency.kind == DependencyKind::kEffects);
          } else if(dependency.kind==DependencyKind::kControl) {
            propagate(dependency);
            RequireTree(static_cast<bool>(dependency.definition),Error::kOwnership);
            const auto& definition=flow.definitions[*dependency.definition];
            RequireTree(definition.value.has_value(),Error::kOwnership);
            auto contribution=dependency;contribution.kind=DependencyKind::kValue;
            contribution.source=NodeId{definition.value->value};
            // Replay this edge's value contribution, never every input of a
            // shared join. Bounded lattice changes keep work O(dependencies).
            propagate(contribution);
          } else propagate(dependency);
        }
      }
    };
    solve();
    // Ungrounded cycles must not invent a numeric value. The lattice only
    // widens; work is bounded by dependency edges times finite domain height.
    for(std::size_t i=0;i<value_count;++i){if(values[i].IsEmpty()||truths[i].Empty())
      update(NodeId{static_cast<std::uint32_t>(i)},values[i].IsEmpty()?K::Language():values[i]);}
    while (deferred && !work.Empty()) {
      const auto item = deferred;
      auto& row = forwards[*item];
      deferred = row.next;
      scratch.SubscribeForward(item, expressions, facts, false);
    }
    grounding = true;
    solve();
    // A fully certified column has already published the unreachable
    // answer everywhere. With a suffix, even a prefix site may share an
    // expression slot with a later write. Replay in physical order.
    if (initialization && !initialization->observations.empty()) {
      for (const auto& reference : flow.references)
        if (!reached[reference.point.value])
          write_initialization(reference, InitializationState::kInitialized);
    }
    RequireTree(!publish || (event_proofs && completion && initialization && publish == &flow && traversal.Size() == events),
                Error::kOwnership);
    FlowNormalKinds result;
    // Resolve every capture before dropping the binding tail, including
    // actions which settled before the last change to their source.
    if (!publish) result.captured_inputs.reserve(captured_nodes.size());
    for (std::size_t i = 0; i < captured_nodes.size(); ++i) {
      if (publish) publish->captured_inputs[i].kinds = captures.Resolve(i);
      else result.captured_inputs.push_back(captures.Resolve(i));
    }
    // The projection consumes domains immediately. Transfer the prefix
    // without a second allocation. Truths outlive the solve in the graph,
    // so do not retain a potentially large fact tail in that result.
    values.resize(expressions);
    result.expressions=std::move(values);
    result.truths = scratch.TakeTruths(truths, expressions);
    if (publish) {
      event_proofs->Bind(flow, traversal, scratch);
    } else if (completion) {
      result.original_effects.resize(events);
      for (std::size_t i = 0; i < events; ++i) {
        const auto expression = flow.events[i].expression;
        result.original_effects[i] = expression && !nodes[event_offset + i].changed && !nodes[expression->value].changed;
      }
    }
    result.executable=std::move(executable);
    result.reached = std::move(reached);
    result.activated_edges = activated_edges;
    result.initialized_reads=std::move(initialized_reads);
    if (!publish) result.read_completions = std::move(owned_reads);
    return result;
  }catch(Error error){return error;}
  catch(const std::bad_alloc&){return Error::kResourceLimit;}
  catch(const std::length_error&){return Error::kResourceLimit;}
}
bool MatchesStates(const FunctionTree& tree, const RecoveryFlow& flow,
                   const FlowValueStates& states, const FlowEffectInput* completion) {
  return (!states.completion || (states.completion == completion && states.tree == &tree)) &&
      states.owner == &flow && states.topology == flow.TopologyStamp() &&
      states.HasCanonicalLayout();
}
}  // namespace
std::variant<FlowNormalKinds,TreeStructureError> AnalyzeFlowNormalKinds(
    const FunctionTree& tree,const RecoveryFlow& flow,const FlowLiveness& live,
    const RecoveryExpressionInput& input,
    const FlowEffectInput* completion,const FlowInitializationProgram* initialization) {
  FlowKindScratch scratch;
  return SolveFlowNormalKinds(tree,flow,{live.live_in.View(),live.reachable,{}},scratch,input,completion,initialization);
}
std::variant<FlowNormalKinds,TreeStructureError> AnalyzeFlowNormalKinds(
    const FunctionTree& tree,const RecoveryFlow& flow,const FlowValueStates& states,
    const RecoveryExpressionInput& input,
    const FlowEffectInput* completion,const FlowInitializationProgram* initialization) {
  if (!MatchesStates(tree, flow, states, completion)) return TreeStructureError::kOwnership;
  FlowKindScratch local;
  return SolveFlowNormalKinds(tree,flow,{LiveBindingView{states.states},states.Reachable(),states.canonical,&states.writes,states.read_sources, &states.forwarding},
                              local,input,completion,initialization);
}
std::variant<FlowNormalKinds,TreeStructureError> SolveProjectionDomains(
    const FunctionTree& tree, RecoveryFlow& flow, const FlowValueStates& states,
    const FlowEffectInput& completion, FlowInitializationProgram& consumed,
    const ProjectionEquations& prepared, RecoveryFlow::BindingTransfers& transfers,
    SolvedEventProofs& proofs, ResultCoverage coverage, FlowTraversal::Replay* replay) {
  proofs.Clear();
  if (!MatchesStates(tree, flow, states, &completion)) return TreeStructureError::kOwnership;
  return SolveFlowNormalKinds(tree, flow,
      {LiveBindingView{states.states}, states.Reachable(), states.canonical, &states.writes, states.read_sources, &states.forwarding},
      prepared.scratch, prepared.input, &completion, nullptr, &prepared, &flow, coverage, replay, &transfers, &consumed, &proofs);
}
}  // namespace abcd::source
