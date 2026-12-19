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
namespace abcd::source {
namespace {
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
    const RecoveryExpressionInput& input,const FlowEffectInput* completion,const FlowInitializationProgram* initialization,
    const ProjectionEquations* prepared = nullptr, RecoveryFlow* publish = nullptr,
    ResultCoverage coverage = ResultCoverage::kIndependent) {
  const MethodPerformanceScope performance(MethodPhase::kFlowNormalKinds, true);
  using K=analysis::ValueKinds;using Error=TreeStructureError;
  try {
    RequireTree(!initialization||(completion&&initialization->owner==&flow&&
        initialization->topology==flow.TopologyStamp()&&
        initialization->events==flow.events.size()&&initialization->completions==flow.edges.size()&&
        initialization->observations.size()==flow.references.size()),Error::kOwnership);
    if(completion)RequireTree(completion->evaluations.size()==tree.expressions.size()&&
        completion->normal_stores.size()==tree.expressions.size()&&
        (completion->assignments.size()==tree.expressions.size()||
          (initialization&&completion->assignments.empty()))&&completion->normal_kinds.empty()&&
        completion->input_kinds.empty(),Error::kOwnership);
    RequireTree(flow.original==input.original&&live.reachable.size()==flow.events.size(),Error::kOwnership);
    if(input.original)CheckOriginalFlow(tree,*input.original);
    const auto* children=input.canonical_order && input.canonical_order->MatchesTree(tree)?input.canonical_order:nullptr;
    const auto expressions=tree.expressions.size(),facts=live.live_in.size(),events=flow.events.size();
    auto* method = input.method && input.method->Matches(tree, input) ? input.method : nullptr;
    if (method) method->transfers.resize(expressions);
    RequireTree(flow.captured_inputs.size()<=std::numeric_limits<std::uint32_t>::max(),Error::kResourceLimit);
    std::size_t caught=0;bool provenance_required=false;
    RequireTree(flow.original_effects.empty()||flow.original_effects.size()==expressions,Error::kOwnership);
    provenance_required = std::any_of(flow.original_effects.begin(), flow.original_effects.end(),
        [](const auto& effect) { return effect.has_value(); });
    for(const auto& definition:flow.definitions){
      if(definition.kind==FlowDefinitionKind::kCatch)++caught;
      provenance_required|=definition.original!=nullptr||definition.original_catch!=nullptr;
    }
    RequireTree(expressions<=std::numeric_limits<std::uint32_t>::max()&&
        facts<=std::numeric_limits<std::uint32_t>::max()-expressions&&
        caught<=std::numeric_limits<std::uint32_t>::max()-expressions-facts&&
        events<=std::numeric_limits<std::uint32_t>::max()-expressions-facts-caught,Error::kResourceLimit);
    using NodeId = FlowKindScratch::NodeId;
    using DependencyKind = FlowKindScratch::DependencyKind;
    using Dependency = FlowKindScratch::Dependency;
    FlowLink guard;
    bool bypass = false;
    using Grounded = analysis::MethodAnalysisContext::Recovery::Grounded;
    struct Alias { std::uint32_t root; FlowLink join; };
    struct Join { std::uint32_t first, end; bool admitted = false; };
    std::pmr::vector<Alias> aliases(&scratch.arena);
    std::pmr::vector<Join> joins(&scratch.arena);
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
    auto& pending = scratch.pending;
    auto& catch_values = FlowKindScratch::Fresh(scratch.catch_values, caught ? flow.definitions.size() : 0);
    auto& catch_entries = FlowKindScratch::Fresh(scratch.catch_entries, caught ? events : 0);
    auto& catch_roots = FlowKindScratch::Fresh(scratch.catch_roots, caught);
    std::size_t root_count=0;
    std::size_t next_catch=expressions+facts;
    if(caught)for(std::size_t i=0;i<flow.definitions.size();++i) {
      if(flow.definitions[i].kind!=FlowDefinitionKind::kCatch)continue;
      const auto entry=flow.definitions[i].catch_entry;
      if(entry)RequireTree(entry->value<events,Error::kOwnership);
      if(entry&&catch_entries[entry->value])catch_values[i]=catch_entries[entry->value];
      else {
        catch_values[i]=NodeId{static_cast<std::uint32_t>(next_catch++)};
        if(entry)catch_entries[entry->value]=catch_values[i];
        catch_roots[root_count++]={static_cast<std::uint32_t>(i)};
      }
    }
    auto& values = FlowKindScratch::Fresh(scratch.work_values, value_count);
    auto& truths = FlowKindScratch::Fresh(scratch.work_truths, value_count);
    const auto* previous = method && initialization && method->refinement.ready &&
        method->refinement.rows.size() == expressions && method->candidate.affected.size() == expressions
        ? method->refinement.rows.data() : nullptr;
    auto& occurrences = FlowKindScratch::Fresh(scratch.occurrences, expressions);
    auto& entries = FlowKindScratch::Fresh(scratch.entries, flow.bindings.size());
    auto& original_entries = FlowKindScratch::Fresh(scratch.original_entries, flow.bindings.size());
    auto& original_results = FlowKindScratch::Fresh(scratch.original_results, expressions);
    RequireTree(flow.original_results.empty()||(input.original&&flow.original_results.size()==input.original->operations.size()),Error::kOwnership);
    const bool indexed = method && coverage == ResultCoverage::kMethodIndex && !flow.original_results.empty();
    provenance_required |= analysis::MethodAnalysisContext::Recovery::OriginalGraph::CollectDomains(
        flow, original_results, method ? &method->original_graph : nullptr, indexed);
    // Entry domain is a type proof from the verified original SSA, not an
    // immutable value/cell identity. Mapped arguments/captures remain unknown
    // through the adapter's exposure/stable-entry contract.
    const auto add_entry = [&](std::uint32_t parameter, K domain) {
      RequireTree(parameter < tree.parameters.size(), Error::kOwnership);
      const auto binding = input.bindings.Storage(tree.parameters[parameter].symbol);
      RequireTree(binding.value < entries.size(), Error::kOwnership);
      entries[binding.value] = entries[binding.value].Join(domain);
      original_entries[binding.value] = 1;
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
        std::identity{}, &scratch.arena);
    const auto fact_node = [&](LiveBinding key) -> std::optional<NodeId> {
      if (const auto found = value_index.Find(key))
        return NodeId{static_cast<std::uint32_t>(expressions + *found)};
      return {};
    };
    auto& captured_nodes = FlowKindScratch::Fresh(scratch.captured_nodes, flow.captured_inputs.size());
    std::vector<K> captured_values;
    captured_values.resize(flow.captured_inputs.size());
    for(std::size_t i=0;i<flow.captured_inputs.size();++i) {
      const auto& input=flow.captured_inputs[i];
      RequireTree(input.action.value<events&&input.value.point.value<events&&input.value.binding.value<flow.bindings.size(),Error::kOwnership);
      const auto& action=flow.events[input.action.value];
      RequireTree(action.kind==FlowEventKind::kEvaluation&&action.input==FlowInputId{static_cast<std::uint32_t>(i)},Error::kOwnership);
      captured_nodes[i]=fact_node({input.value.point,input.value.binding});
      if(!captured_nodes[i])captured_values[i]=K::Language();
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
      return entry_domain(binding)||flow.BindingUnit(binding)==FlowUnitCapability::kCurrent;
    };
    FlowWrites local_writes;
    if (!live.writes) {
      for (const auto& reference : flow.references) local_writes.Observe(reference, events);
      live.writes = &local_writes;
    }
    RequireTree(live.writes->SupportsKindSolver(), Error::kOwnership);
    // Each input is an expression edge or a sparse incoming liveness fact.
    // No read x definition relation, per-binding graph walk or layout test.

    auto& missing = FlowKindScratch::Fresh(scratch.missing, completion ? events : 0);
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
        if(captured_nodes[i])dependency(*captured_nodes[i],event_node(flow.captured_inputs[i].action),DependencyKind::kEffects,{});
      }
      // A pending exception is an explicit join, not the normal result of the
      // throwing operation. One sparse node per catch shares value dependencies
      // with ordinary definitions; implicit failures conservatively contribute
      // Language. Cleanup precision gaps cannot invent a known payload.
      for(std::size_t root=0;root<root_count;++root) {
        const auto i=catch_roots[root].value;
        const auto target=*catch_values[i];const auto& definition=flow.definitions[i];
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
        // Canonical postorder ensures each changed producer has already
        // invalidated this equation. No candidate guard or binding is cached.
        if (ordered && base && method->transfers[i].closed_index && !occurrences[i].dirty_input) {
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
              row.gate = transfer.gate;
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
          // A shared child keeps one reverse edge and adds any extra parents
          // to this candidate's ordinary proof list.
          if (!method || !method->transfers[i].proof_children_indexed) {
            bool complete = true;
            VisitRecoveryChildren(tree, children, ExprId{target.value}, [&](ExprId id) {
              RequireTree(id.value < expressions, Error::kOwnership);
              if (first == id || second == id) return;
              if (retain_parent(id)) return;
              complete = false;
              dependency(NodeId{id.value}, target, DependencyKind::kProvenance, {});
            });
            if (method) method->transfers[i].proof_children_indexed = complete;
            indexed_inputs &= complete;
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
      const auto sites = indexed ? method->original_graph.results.size() : flow.original_results.size();
      for (std::size_t n = 0; n < sites; ++n) {
        const auto& occurrence = flow.original_results[indexed ? method->original_graph.results[n].operation.value : n];
        if (!occurrence) continue;
        dependency(event_node(occurrence->entry),NodeId{occurrence->expression.value},DependencyKind::kProvenance,{});
      }
      // Numeric updates have one captured input, a throwing conversion and a
      // success-only store. Prefix/postfix differ in value, but both normal
      // results have this numeric category. Never lend their old finite range
      // to the incremented/decremented value or query the cell after coercion.
      for(const auto& definition:flow.definitions) {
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
        if(tracked_binding(reference.binding)) {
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
            !tracked_binding(reference.binding)) {
          values[target.value] = previous[target.value].kinds;
          truths[target.value] = previous[target.value].truth;
          nodes[target.value].result = FlowKindScratch::NodeState::Result::kFixed;
        } else constant(target, K::Language());
        invalidate(target);
      }
      if (method && initialization) aliases.reserve(facts);
      for(std::uint32_t i=0;i<facts;++i) {
        if (method && initialization) aliases.push_back({i, {}});
        const auto& fact=live.live_in[i];
        const NodeId target{static_cast<std::uint32_t>(expressions+i)};
        if(!tracked_binding(fact.binding)||!live.reachable[fact.point.value]){
          constant(target,K::Language());invalidate(target);continue;
        }
        const auto& event=flow.events[fact.point.value];
        if(!live.canonical.empty()&&live.canonical[i]!=fact.point) {
          // The sparse index proves unchanged transport, not execution. Keep
          // this query's last completion guard so an unexecuted read contributes
          // no value even when its dominating definition already completed.
          const auto source=fact_node({live.canonical[i],fact.binding});RequireTree(source.has_value(),Error::kOwnership);
          for(auto edge=event.incoming;edge;edge=flow.edges[*edge].incoming) {
            if(!live.reachable[flow.edges[*edge].from.value])continue;
            guard=completion?FlowLink(*edge):FlowLink{};
            if(flow.TransferBinding(fact.binding,flow.edges[*edge])!=FlowUnitTransfer::kPreserved){constant(target,K::Language());invalidate(target);}
            else dependency(*source,target,DependencyKind::kValue,{});
          }
          guard={};continue;
        }
        const auto start = scratch.forwards.size();
        const auto transfer = flow.TransferForBinding(fact.binding);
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
                    if(generated.write)dependency(NodeId{generated.write->value},target,DependencyKind::kProvenance,{});
                    const auto* proof = method && flow.original ?
                        method->proofs.Resolve(flow, generated, method->original_graph) : nullptr;
                    if(const auto owner = proof ? proof->control : OriginalDefinitionControl(flow,*generated.original))
                      if(const auto control=FindFlowOriginalControl(flow,*owner);control&&control->test) {
                        // Domain/certificate changes replay existing value
                        // contributions; a predicate is never the stored value.
                        dependency(NodeId{control->expression.value},target,DependencyKind::kControl,definition);
                      }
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
                  const bool admitted=entry_domain(fact.binding)&&original_entries[fact.binding.value];
                  constant(target,admitted&&!entries[fact.binding.value].IsEmpty()?entries[fact.binding.value]:K::Language());
                  if(!admitted)invalidate(target);
                  continue;
                }
                case FlowDefinitionKind::kCatch:
                  dependency(event_node(generated.point),target,DependencyKind::kProvenance,{});
                  RequireTree(catch_values[definition->value].has_value(),Error::kOwnership);
                  dependency(*catch_values[definition->value],target,DependencyKind::kValue,definition);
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
          if(flow.bindings[fact.binding.value].MayBeChangedByUserCode()) {
            if(completion) {
              callback(target, *edge);
            } else if(prior.MayInvokeUserCode(flow.edges[*edge].completion)) {
              constant(target,K::Language());invalidate(target);continue;
            }
          }
          if(live.writes->Contains(predecessor, fact.binding)){constant(target,K::Language());invalidate(target);continue;}
          LiveBinding prior_binding{predecessor, fact.binding};
          if (live.forwarding && *live.forwarding)
            prior_binding = (*live.forwarding)->Forward(flow, prior_binding);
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
        if (!aliases.empty() && !copied && arms && fact.point != flow.entry &&
            scratch.forwards.size() - start == arms &&
            !flow.bindings[fact.binding.value].MayBeChangedByUserCode()) {
          if (arms == 1) {
            aliases[i].root = static_cast<std::uint32_t>(scratch.forwards[start].source.value - expressions);
          } else {
            aliases[i].join = FlowLink{joins.size()};
            joins.push_back({static_cast<std::uint32_t>(start),
                             static_cast<std::uint32_t>(scratch.forwards.size())});
          }
        }
      }
      if (!joins.empty()) {
        if (!method->grounded) method->grounded = std::make_unique<Grounded>();
        auto& graph = method->grounded->bindings;
        graph.Begin(joins.size());
        // Collapse single-parent transports. Only the join-to-join equations
        // persist. Names of external producers are local to the equation set.
        for (std::uint32_t j = 0; j < joins.size(); ++j) {
          const auto& join = joins[j];
          std::uint32_t last = UINT32_MAX;
          for (auto n = join.first; n < join.end; ++n) {
            auto id = static_cast<std::uint32_t>(scratch.forwards[n].source.value - expressions);
            while (aliases[id].root != id) {
              aliases[id].root = aliases[aliases[id].root].root;
              id = aliases[id].root;
            }
            if (last == id) continue;
            last = id;
            if (aliases[id].join) graph.Connect(*aliases[id].join, j);
            else graph.Seed(j, {id+1});
          }
        }
        graph.Solve();
        std::uint32_t mixed = 0;
        for (std::uint32_t j = 0; j < joins.size(); ++j) {
          const auto origin = graph.Value(j).id;
          if (origin == UINT32_MAX) {
            const auto target = scratch.forwards[joins[j].first].target;
            // Alias compression is over. Reuse its root field as a dense
            // index for dynamic transitions, not a physical node identity.
            aliases[target.value - expressions].root = mixed++;
            for (auto n = joins[j].first; n < joins[j].end; ++n)
              scratch.forwards[n].mixed = true;
            continue;
          }
          if (!origin) continue;
          for (auto n = joins[j].first; n < joins[j].end; ++n)
            scratch.forwards[n].common = true;
        }
        method->grounded->mixed.resize(mixed);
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
                ++missing[i];
              }
            } else {
              dependency(source, target, event.kind == FlowEventKind::kPropertyReference ?
                  DependencyKind::kEffects : DependencyKind::kReadiness, {});
            }
            // Operand kinds wake only an effect that reads them, and never
            // re-evaluate the committed write of a definition.
            const auto& node = tree.expressions[event.expression->value].expression;
            if (!event.definition && NormalValueEffectsReadOperands(node))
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
                    if (!subscribed.wakes_effect) ++missing[i];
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
    auto& proof_heads = FlowKindScratch::Fresh(scratch.proof_heads, provenance_required ? count : 0);
    auto& proofs = FlowKindScratch::Fresh(scratch.proofs);
    if (provenance_required) proofs.reserve(expressions);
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
    auto& edge_rows = FlowKindScratch::Fresh(scratch.edge_rows, completion ? flow.edges.size() : 0);
    auto& edge_inputs = FlowKindScratch::Fresh(scratch.edge_inputs);
    edge_inputs.reserve(std::min(facts, edge_rows.size() / 4));
    // Row IDs survive growth. Callers finish linking each input before
    // requesting another row. The solve itself never inserts new rows.
    const auto inputs_for = [&](std::uint32_t edge) -> FlowKindScratch::EdgeInputs& {
      auto& id = edge_rows[edge];
      if (!id) {
        id = FlowLink{edge_inputs.size()};
        edge_inputs.emplace_back();
      }
      return edge_inputs[*id];
    };
    // Only activated edges contribute. During one solve guards never close
    // and values only widen, so the join of contributions held back by a
    // proof suffices when that proof is withdrawn. Never carry it to a trial.
    const auto& withheld = scratch.withheld;
    auto& forwards = FlowKindScratch::Fresh(scratch.forwards);
    const bool projected = live.forwarding && live.forwarding->has_value();
    auto& forward_heads = FlowKindScratch::Fresh(scratch.forward_heads, (method || projected) && completion ? facts : 0);
    forwards.reserve(forward_heads.size());
    // Values and initialization nodes have disjoint IDs in the same worklist.
    // Each releases waiting consumers exactly once, on its first non-bottom result.
    auto& effect_demand = FlowKindScratch::Fresh(scratch.effect_demand, completion ? events : 0);
    auto& executable = FlowKindScratch::Fresh(scratch.work_edges, completion ? flow.edges.size() : 0);
    std::vector<std::uint8_t> reached(completion ? events : 0);
    std::size_t activated_edges = 0;
    if(completion)for(const auto& edge:flow.edges) {
      if(!edge.active||edge.completion!=FlowCompletion::kThrow)continue;
      RequireTree(edge.from.value<events,Error::kOwnership);
      if(flow.events[edge.from.value].expression)effect_demand[edge.from.value]=1;
    }
    const auto enqueue=[&](NodeId id){if(!nodes[id.value].queued){nodes[id.value].queued=true;pending.push_back(id);}};
    const auto invalidate = [&](NodeId id) {
      auto& node = nodes[id.value];
      if (node.changed) return;
      node.changed = true;
      // A dormant forwarding edge samples both domain and proof on first
      // activation. With no active consumers and no suspended contribution
      // this withdrawal is already complete. Never suppress a cap replay.
      const auto fact = id.value - expressions;
      if (fact < forward_heads.size() && !forward_heads[fact] && !heads[id.value] &&
          (!provenance_required || !proof_heads[id.value]) && (fact >= withheld.size() || withheld[fact].kinds.IsEmpty())) return;
      // Before first readiness no outgoing edge has fired. With no proof
      // consumers there is nothing to propagate until reachability and the
      // final input meet. Both paths consult the same persistent changed bit.
      const auto point = id.value - event_offset;
      if (point < reached.size() && (!reached[point] || missing[point]) &&
          !proof_heads[id.value] && (id.value >= heads.size() || !heads[id.value])) return;
      enqueue(id);
    };
    const auto publish_domain=[&](NodeId id, K joined, TruthDomains joined_truth) {
      auto& value=values[id.value];auto& truth=truths[id.value];
      if(joined==value&&joined_truth==truth)return;
      auto& state = nodes[id.value];
      state.kinds_dirty |= joined != value;
      state.truth_dirty |= joined_truth != truth;
      value = joined;
      truth = joined_truth;
      // Mutable users of an early fixed seed read its domain directly.
      // Definition and control consumers are already indexed at that point.
      if (heads[id.value] || (id.value < expressions &&
          (occurrences[id.value].wakes_parent || occurrences[id.value].wakes_effect || occurrences[id.value].WakesAction())) ||
          (id.value - expressions < forward_heads.size() &&
                              forward_heads[id.value - expressions])) enqueue(id);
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
      const auto original=original_results[target.value];
      // Inline results and stored results use the same operand/completion
      // validity. Operand correspondence is not a result-domain certificate.
      if (apply_cap && !nodes[target.value].changed && !original.IsEmpty()) {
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
      if (occurrences[i].occurrence != ValueOccurrence::kUnmodeled ||
          std::holds_alternative<FlowBindingValue>(equations[i])) return;
      canonical &= !std::holds_alternative<FlowBindingValue>(input.equations[i]) &&
          !input.bindings.replacements[i] && !input.bindings.transports[i] &&
          !input.bindings.read_literals[i] && !input.bindings.read_sources[i];
      auto& fixed = method->transfers[i].settled.fixed;
      const NodeId id{static_cast<std::uint32_t>(i)};
      const auto result = canonical && !fixed.kinds.IsEmpty() ? fixed : expression(id, false);
      if (result.kinds.IsEmpty() || result.truth.Empty()) return;
      const auto cap = original_results[i];
      if (!cap.IsEmpty() && result.Meet(cap) != result) return;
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
        auto& head = guard ? inputs_for(*guard).commits : proof_heads[source.value];
        const FlowLink id{proofs.size()};
        proofs.push_back({target, head});
        head = id;
        return;
      }
      // A binding read consumes the same domain and withdrawal as an
      // identity copy. It is immediately live, whereas a forwarded fact
      // first waits for its own completion. Neither needs an equation row.
      if ((method || projected) && completion && kind == DependencyKind::kValue && !definition &&
          source.value - expressions < facts &&
          ((guard && target.value - expressions < facts) ||
           (target.value < expressions && occurrences[target.value].occurrence == ValueOccurrence::kRead))) {
        auto& head = guard ? inputs_for(*guard).forwards : forward_heads[source.value - expressions];
        const FlowLink id{forwards.size()};
        forwards.push_back({source, target, head, bypass});
        head = id;
        return;
      }
      // A non-local guard may name a different event. Allocate general
      // event use lists only in that case, preserving its independent wakeup.
      if (source.value >= heads.size()) heads.resize(count);
      const FlowLink id{dependencies.size()};
      const auto definition_link=definition?FlowLink(definition->value):FlowLink{};
      auto& row = dependencies.Append(Dependency{source,target,definition_link,heads[source.value],{},guard,kind});
      heads[source.value]=id;
      if(kind==DependencyKind::kValue||kind==DependencyKind::kNumeric) {
        RequireTree(target.value<value_count,Error::kOwnership);
        if (definition) RequireTree(target.value - expressions < facts, Error::kOwnership);
      }
      if(guard){auto& head=inputs_for(*guard).dependencies;row.guarded_next=head;head=id;}
      if(kind==DependencyKind::kEffects||kind==DependencyKind::kReadiness)++missing[target.value-event_offset];
    },[&](NodeId target) {
      const FlowLink id{invalidations.size()};
      auto& row = invalidations.emplace_back(Invalidation{target,{}});
      if(guard){auto& head=inputs_for(*guard).invalidations;row.next=head;head=id;}
      else append_seed(invalidations, id, first_invalidation, last_invalidation);
    }, [&](NodeId target, std::uint32_t edge) {
      // A callback both loses the binding proof and admits all values.
      // Keep one target per exposed fact and one effect test per completion.
      auto& head = inputs_for(edge).callbacks;
      if (!head && flow.edges[edge].completion != FlowCompletion::kConservativeCleanup)
        effect_demand[flow.edges[edge].from.value] = 1;
      const FlowLink id{invalidations.size()};
      invalidations.push_back({target, head});
      head = id;
    }, certify);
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
    using StoreRetention = FlowKindScratch::StoreRetention;
    std::vector<std::uint8_t> initialized_reads;
    // Private projections publish directly to their graph. Standalone
    // analyses own their completion array after the workspace is reused.
    std::vector<FlowReadCompletion> owned_reads;
    auto& read_completions = publish ? scratch.read_completions : owned_reads;
    read_completions.clear();
    if (initialization) read_completions.resize(events);
    static_assert(ExpressionEvaluation{} == ExpressionEvaluation::kRequired);
    auto& assignments = FlowKindScratch::Fresh(scratch.assignments, initialization ? expressions : 0);
    auto& store_retention = FlowKindScratch::Fresh(scratch.store_retention, initialization ? expressions : 0);
    auto& initialization_states = FlowKindScratch::Fresh(scratch.initialization_states, initialization_count);
    auto& initialization_heads = FlowKindScratch::Fresh(scratch.initialization_heads, initialization_count);
    auto& observers = FlowKindScratch::Fresh(scratch.observers, initialization_count);
    auto& initialization_links = FlowKindScratch::Fresh(scratch.initialization_links,
        initialization ? initialization->clauses.size() : 0);
    auto& initialization_edges = FlowKindScratch::Fresh(scratch.initialization_edges,
        initialization_links.empty() ? 0 : flow.edges.size());
    auto& observer_next = FlowKindScratch::Fresh(scratch.observer_next, initialization_count ? flow.references.size() : 0);
    initialized_reads.resize(initialization?expressions:0);
    auto& normal_stores = FlowKindScratch::Fresh(scratch.normal_stores, initialization ? expressions : 0);
    const auto initialization_value=[](FlowInitializationValue value) {
      return value==FlowInitializationValue::kInitialized?InitializationState::kInitialized:InitializationState::kUninitialized;
    };
    const auto initialization_input=[&](const FlowInitializationInput& value) {
      if(const auto* literal=std::get_if<FlowInitializationValue>(&value))return initialization_value(*literal);
      const auto state=std::get<FlowInitializationId>(value).value;
      RequireTree(state<initialization_states.size(),Error::kOwnership);return initialization_states[state];
    };
    const auto publish_initialization=[&](std::size_t reference_index,InitializationState state) {
      const auto& reference=flow.references[reference_index];const bool initialized=state==InitializationState::kInitialized;
      if(reference.kind==FlowReferenceKind::kRead)
        read_completions[reference.point.value]=initialized?FlowReadCompletion::kInitialized:FlowReadCompletion::kUnproved;
      if(const auto* expression=std::get_if<ExprId>(&reference.site)) {
        const auto id=expression->value;initialized_reads[id]=initialized;
        if(reference.kind==FlowReferenceKind::kWrite) {
          normal_stores[id] = method ? method->refinement.NormalStore(tree, *expression, initialized)
              : InitializedStore(tree, tree.expressions[id].expression, initialized);
          switch(store_retention[id]) {
            case StoreRetention::kObservable:assignments[id]=ExpressionEvaluation::kRequired;break;
            case StoreRetention::kPrivateAssignment:
              assignments[id]=normal_stores[id]?ExpressionEvaluation::kInert:ExpressionEvaluation::kRequired;break;
            case StoreRetention::kInitialization:assignments[id]=ExpressionEvaluation::kInert;break;
          }
        }
      }
      // Reachability and the last missing input each check the other.
      // Proof consumers can request an earlier wakeup through invalidate().
      if (reached[reference.point.value] && !missing[reference.point.value])
        enqueue(event_node(reference.point));
    };
    const auto update_initialization=[&](FlowInitializationId id,InitializationState value) {
      RequireTree(id.value<initialization_states.size(),Error::kOwnership);
      auto& current=initialization_states[id.value];
      const auto joined=static_cast<InitializationState>(static_cast<std::uint8_t>(current)|static_cast<std::uint8_t>(value));
      if (current == joined) return;
      current = joined;
      const NodeId node{static_cast<std::uint32_t>(value_count + id.value)};
      // A leaf observation can resume its prior initialized state on the
      // first live witness. No guard is assumed from the previous graph.
      // A second arm adding Uninitialized must still withdraw that proof.
      const auto observer = observers[id.value];
      if (previous && joined == InitializationState::kInitialized && observer &&
          !observer_next[*observer] && !initialization_heads[id.value]) {
        const auto& ref = flow.references[*observer];
        const auto* read = std::get_if<ExprId>(&ref.site);
        if (read && read->value < expressions && previous[read->value].read &&
            ref.kind == FlowReferenceKind::kRead && !method->candidate.affected[read->value]) {
          auto& waiting = missing[ref.point.value];
          RequireTree(waiting != 0, Error::kOwnership);
          --waiting;
          nodes[node.value].resolved = true;
          publish_initialization(*observer, joined);
          return;
        }
      }
      enqueue(node);
    };
    if(initialization) {
      const bool seed_assignments=completion->assignments.empty();
      if(!seed_assignments)
        std::copy(completion->assignments.begin(),completion->assignments.end(),assignments.begin());
      for(const auto& definition:flow.definitions) {
        if(!definition.write || (definition.kind!=FlowDefinitionKind::kAssignment&&
            definition.kind!=FlowDefinitionKind::kInitializer)) continue;
        const auto write=definition.write->value;
        RequireTree(write<expressions,Error::kOwnership);
        if(seed_assignments)
          assignments[write]=definition.effect==FlowWriteEffect::kInert?
              ExpressionEvaluation::kInert:ExpressionEvaluation::kRequired;
        if (flow.events[definition.point.value].carried_intrinsic ||
            flow.bindings[definition.binding.value].exposure != FlowBindingExposure::kPrivate) continue;
        store_retention[write]=definition.kind==FlowDefinitionKind::kInitializer?
            StoreRetention::kInitialization:StoreRetention::kPrivateAssignment;
      }
      for(std::size_t i=0;i<initialization->clauses.size();++i) {
        const auto& clause=initialization->clauses[i];auto& link=initialization_links[i];
        RequireTree(clause.target.value<initialization_count,Error::kOwnership);
        if(const auto* source=std::get_if<FlowInitializationId>(&clause.input)) {
          RequireTree(source->value<initialization_count,Error::kOwnership);
          link.source_next=initialization_heads[source->value];initialization_heads[source->value]=FlowLink(i);
        }
        if(clause.completion) {
          RequireTree(*clause.completion<flow.edges.size()&&flow.edges[*clause.completion].active,Error::kOwnership);
          link.completion_next=initialization_edges[*clause.completion];initialization_edges[*clause.completion]=FlowLink(i);
        } else update_initialization(clause.target,initialization_input(clause.input));
      }
      for (std::size_t i = 0; i < flow.references.size(); ++i) {
        const auto& reference = flow.references[i];
        const auto& observation = initialization->observations[i];
        if (const auto* source = std::get_if<FlowInitializationId>(&observation)) {
          RequireTree(source->value < initialization_count, Error::kOwnership);
          observer_next[i] = observers[source->value];
          observers[source->value] = FlowLink(i);
          ++missing[reference.point.value];
        } else publish_initialization(i, initialization_input(observation));
      }
    }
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
    const auto reach = [&](FlowPoint point) {
      // Contract a ready straight-line segment without allocating worklist
      // slots. Inspect only the current candidate's edges. A later proof
      // withdrawal still enters the ordinary queue and crosses active edges.
      while (!reached[point.value]) {
        reached[point.value] = 1;
        const auto id = event_node(point);
        // For events, resolved records first reach after cycle grounding.
        nodes[id.value].resolved = grounding;
        if (missing[point.value]) return;
        const auto& event = flow.events[point.value];
        const auto edge = event.outgoing;
        if (nodes[id.value].changed || event.input || effect_demand[point.value] ||
            !edge || flow.edges[*edge].outgoing || edge_rows[*edge] ||
            (!initialization_edges.empty() && initialization_edges[*edge]) ||
            flow.edges[*edge].completion != FlowCompletion::kNormal) {
          enqueue(id);
          return;
        }
        executable[*edge] = 1;
        ++activated_edges;
        point = flow.edges[*edge].to;
      }
    };
    const auto forward = [&](const FlowKindScratch::Forward& row) {
      const auto source = row.source.value;
      const auto target = row.target.value;
      if (nodes[source].changed && !nodes[target].changed) invalidate(row.target);
      // Proof loss is independent of the value delta. A redundant arm of
      // a join stays subscribed in case its source widens later.
      if (values[source] == values[target] && truths[source] == truths[target]) return;
      // Reactivate the prior read cell on its first live subscription.
      // Never let a cached domain justify its own guard. A later input may
      // still widen the cell or withdraw its proof via the ordinary index.
      if (target < expressions && previous && previous[target].canonical && values[target].IsEmpty() &&
          !method->candidate.affected[target] && previous[target].kinds == values[source] &&
          previous[target].truth == truths[source]) {
        values[target] = previous[target].kinds;
        truths[target] = previous[target].truth;
        auto& cell = nodes[target];
        cell.kinds_dirty = cell.truth_dirty = true;
        enqueue(row.target);
        return;
      }
      if (row.mixed && !values[target].IsEmpty()) {
        // Active-arm state is the join of the contributions admitted so
        // far. A deleted/dormant arm contributes nothing. Reuse a transition
        // only on its actual operands, never on a stale activation mask.
        auto& state = method->grounded->mixed[aliases[target - expressions].root];
        const auto next = state.Merge(domain(target), domain(source));
        publish_domain(row.target, next.kinds, next.truth);
        return;
      }
      update(row.target, domain(source));
    };
    // Both resumed and newly solved completions bind their current users.
    // No edge number, suspended contribution or proof arc crosses revisions.
    const auto activate = [&](NodeId source, FlowLink edge) {
      const auto& state = nodes[source.value];
      const auto& route = flow.edges[*edge];
      executable[*edge]=1;
      ++activated_edges;
      if(!initialization_edges.empty())for(auto item=initialization_edges[*edge];item;item=initialization_links[*item].completion_next) {
        const auto& clause=initialization->clauses[*item];update_initialization(clause.target,initialization_input(clause.input));
      }
      reach(route.to);
      if(provenance_required&&nodes[source.value].changed)invalidate(event_node(route.to));
      const auto row_id = edge_rows[*edge];
      if (!row_id) return;
      auto& seeds = edge_inputs[*row_id];
      // Edges activate monotonically. Replay the current fact once
      // (including any previous withdrawal), then listen to changes.
      auto& dormant = seeds.forwards;
      while (dormant) {
        const auto item = dormant;
        auto& row = forwards[*item];
        dormant = row.next;
        if (row.common && !grounding) {
          auto& join = joins[*aliases[row.target.value - expressions].join];
          if (join.admitted) {
            row.next = deferred;
            deferred = item;
            continue;
          }
          join.admitted = true;
        }
        auto& head = forward_heads[row.source.value - expressions];
        row.next = head;
        head = item;
        // Before this event was reachable, its elided input was at
        // bottom. Grounding gave that input the language domain,
        // even when the upstream producer had a precise value.
        // Keep forwarding later proof loss independently.
        if (row.bypass && state.resolved) update(row.target, K::Language());
        forward(row);
      }
      // A withdrawal before activation already invalidates this
      // contribution. Otherwise splice it into the source's ordinary
      // proof chain for a later withdrawal, without copying the row.
      while (seeds.commits) {
        const auto item = seeds.commits;
        auto& arc = proofs[*item];
        seeds.commits = arc.next;
        if (state.changed) invalidate(arc.target);
        else {
          arc.next = proof_heads[source.value];
          proof_heads[source.value] = item;
        }
      }
      for(auto item=seeds.dependencies;item;item=dependencies[*item].guarded_next){propagate(dependencies[*item]);}
      for (auto item = seeds.invalidations; item; item = invalidations[*item].next)
        invalidate(invalidations[*item].target);
      for (auto item = seeds.constants; item; item = constants[*item].next)
        update(constants[*item].target, constants[*item].value);
    };
    const auto resume = [&](NodeId source, NodeId target) {
      if (source.value >= expressions || !previous || nodes[target.value].queued) return false;
      const auto point = target.value - event_offset;
      const auto& event = flow.events[point];
      const auto& saved = previous[source.value];
      if (event.expression != ExprId{source.value} || event.input || event.definition ||
          event.carried_intrinsic || event.initialized_receiver_read ||
          saved.truth != truths[source.value] || method->candidate.affected[source.value]) return false;
      if (event.kind == FlowEventKind::kRead) {
        if (!saved.read || saved.kinds != values[source.value] ||
            read_completions[point] != FlowReadCompletion::kInitialized) return false;
        FlowLink normal;
        for (auto e = event.outgoing; e; e = flow.edges[*e].outgoing) {
          const auto type = flow.edges[*e].completion;
          if (type == FlowCompletion::kThrow) continue;
          if (type != FlowCompletion::kNormal || normal) return false;
          normal = e;
        }
        if (!normal || executable[*normal]) return false;
        activate(target, normal);
        return true;
      }
      // Truth and nullish guards consume only the current truth domain.
      // A later widening still notifies the ordinary event and can open
      // the other arm. Never carry over an edge identity or callback.
      if (!saved.canonical || saved.truth.Empty() || effect_demand[point] ||
          (event.kind != FlowEventKind::kTruthBranch && event.kind != FlowEventKind::kNullishBranch))
        return false;
      const auto mask = event.kind == FlowEventKind::kTruthBranch ? TruthDomains::Truthy() : TruthDomains::Nullish();
      for (auto e = event.outgoing; e; e = flow.edges[*e].outgoing) {
        const auto type = flow.edges[*e].completion;
        if (type != FlowCompletion::kTaken && type != FlowCompletion::kNotTaken) return false;
      }
      for (auto e = event.outgoing; e; e = flow.edges[*e].outgoing) {
        const auto admitted = flow.edges[*e].completion == FlowCompletion::kTaken ? mask : mask.Complement();
        if (!executable[*e] && !(saved.truth & admitted).Empty()) activate(target, e);
      }
      return true;
    };
    if (completion) reach(flow.entry);
    const auto solve=[&] {
      while(!pending.empty()) {
        const auto source=pending.back();pending.pop_back();
        // Snapshot this wakeup before a self edge can enqueue a new delta.
        auto& state = nodes[source.value];
        const bool kinds_dirty = state.kinds_dirty;
        const bool truth_dirty = state.truth_dirty;
        state.queued = state.kinds_dirty = state.truth_dirty = false;
        const bool withdraw=state.changed&&!state.propagated;
        if(withdraw) {
          nodes[source.value].propagated=true;
          // Unconditional proof-only arcs are cold during value propagation.
          // Guarded arcs stay in the joint index and replay on activation.
          // A replacement, literal or binding bypasses the parent's syntax
          // equation. Its proof must then depend solely on current inputs.
          if (method && source.value < expressions) {
            if (occurrences[source.value].action != ActionUse::kNone)
              invalidate(event_node(flow.actions[source.value]->before));
            const auto parent = method->transfers[source.value].dependencies.proof_parent;
            if (parent && occurrences[parent->value].base_equation)
              invalidate(NodeId{parent->value});
          }
          for (auto link = proof_heads[source.value]; link; link = proofs[*link].next)
            invalidate(proofs[*link].target);
          // Only a cap that actually narrowed a contribution needs replay.
          // Operand changes still evaluate the equation with current proof
          // validity, even if withdrawal precedes the first non-bottom value.
          if (state.result == FlowKindScratch::NodeState::Result::kRestricted)
            update(source, expression(source));
          const auto fact = source.value - expressions;
          if (fact < withheld.size() && !withheld[fact].kinds.IsEmpty())
            update(source, withheld[fact]);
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
          if(!reached[point]||missing[point])continue;
          const auto& event=flow.events[point];
          if(event.input) {
            const auto id=event.input->value;
            captured_values[id]=captured_nodes[id]?values[captured_nodes[id]->value]:K::Language();
          }
          // All completions and callbacks are monotone. Once every arm is
          // live and its callbacks have fired, only a withdrawal can matter.
          // The proof consumers above and the current successors still see it.
          if (state.Settled()) {
            if (withdraw && provenance_required)
              for (auto e = event.outgoing; e; e = flow.edges[*e].outgoing)
                invalidate(event_node(flow.edges[*e].to));
            continue;
          }
          // The fixed point only observes throwable completions and callback
          // guards on exposed cells. Final source retention is computed from
          // the solved domains by RefineRecoveryFlowEffects.
          // Every wakeup evaluates the current proof and visits all outgoing
          // edges before processing another event. No effect survives it.
          FlowEventEffects effects;
          if(effect_demand[point]) {
            auto facts=*completion;facts.normal_kinds={values.data(),expressions};
            facts.input_kinds=captured_values;
            if(initialization) {
              facts.normal_stores=normal_stores;facts.assignments=assignments;
            }
            const FlowEventProof proof{
                initialization ? read_completions[point] : event.read_completion,
                event.expression && !nodes[source.value].changed && !nodes[event.expression->value].changed};
            using Gate = analysis::MethodAnalysisContext::Recovery::Transfer::Gate;
            auto gate = Gate::kDynamic;
            if (method && event.kind == FlowEventKind::kEvaluation && event.expression &&
                !event.definition && !event.carried_intrinsic && !event.initialized_receiver_read && !event.input) {
              const auto i = event.expression->value;
              gate = method->transfers[i].Completion(tree.expressions[i].expression);
            }
            if (gate != Gate::kDynamic) {
              const auto id = event.expression->value;
              auto intrinsic = gate == Gate::kCallback && facts.evaluations[id] == ExpressionEvaluation::kRequired
                  ? CallbackEffects() : SourceEffects{};
              // The intrinsic is permanent, but its raw proof is revocable
              // independently of both operand kinds and the incoming path.
              effects = ApplyRecoveryEffectProof(flow, *event.expression, proof,
                                                 intrinsic.Evaluation(), intrinsic);
            } else {
              effects = method && event.kind == FlowEventKind::kRead && event.expression
                  ? method->reads.Resolve(flow, tree, event, facts, proof)
                  : EvaluateFlowEventEffects(flow, tree, event, facts, proof);
            }
          }
          bool settled = true;
          for(auto edge=event.outgoing;edge;edge=flow.edges[*edge].outgoing) {
            const auto& route=flow.edges[*edge];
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
                (event.NonThrowingIterationBinding() ||
                 (event.expression && effects.intrinsic &&
                  effects.intrinsic->exceptional == analysis::ExceptionalCompletion::kImpossible))) {
              settled = false;
              continue;
            }
            if (activates) activate(source, edge);
            const auto row_id = edge_rows[*edge];
            if (!row_id) continue;
            auto& seeds = edge_inputs[*row_id];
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
          if (settled && !event.input) state.result = FlowKindScratch::NodeState::Result::kFixed;
          continue;
        }
        if(source.value>=value_count) {
          const auto state=source.value-value_count;
          const bool first = !nodes[source.value].resolved &&
              initialization_states[state] != InitializationState::kUnreachable;
          if (first) nodes[source.value].resolved = true;
          for(auto item=initialization_heads[state];item;item=initialization_links[*item].source_next) {
            const auto& clause=initialization->clauses[*item];
            if(!clause.completion||executable[*clause.completion])update_initialization(clause.target,initialization_states[state]);
          }
          for(auto item=observers[state];item;item=observer_next[*item]) {
            const auto point=flow.references[*item].point;
            if(first){RequireTree(missing[point.value]>0,Error::kOwnership);--missing[point.value];}
            publish_initialization(*item,initialization_states[state]);
          }
          continue;
        }
        // Fixed inputs were already read when the parent was seeded. A
        // mutable input may widen or lose a cap after activation.
        if (source.value < expressions && occurrences[source.value].wakes_parent &&
            (kinds_dirty || truth_dirty || state.kinds_dirty || state.truth_dirty)) {
          const NodeId target{method->transfers[source.value].dependencies.proof_parent->value};
          update(target, expression(target));
        }
        const auto fact_index = source.value - expressions;
        if (fact_index < forward_heads.size()) {
          for (auto item = forward_heads[fact_index]; item; item = forwards[*item].next)
            forward(forwards[*item]);
        }
        const bool first = completion && !state.resolved && !values[source.value].IsEmpty();
        if (first) state.resolved = true;
        const auto notify = [&](NodeId target, bool effects) {
          const auto point = target.value - event_offset;
          auto& unresolved = missing[point];
          if (first) {
            RequireTree(unresolved > 0, Error::kOwnership);
            --unresolved;
          }
          if (unresolved || !reached[point] || nodes[target.value].Settled()) return;
          if (first && resume(source, target)) return;
          const auto kind = flow.events[point].kind;
          const bool predicate = kind == FlowEventKind::kTruthBranch || kind == FlowEventKind::kNullishBranch;
          if (first || (predicate && (truth_dirty || withdraw)) ||
              (effect_demand[point] && effects && (kinds_dirty || withdraw))) enqueue(target);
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
    while (deferred && !pending.empty()) {
      const auto item = deferred;
      auto& row = forwards[*item];
      deferred = row.next;
      auto& head = forward_heads[row.source.value - expressions];
      row.next = head;
      head = item;
    }
    grounding = true;
    solve();
    if(initialization)for(std::size_t i=0;i<flow.references.size();++i) {
      if(!reached[flow.references[i].point.value])publish_initialization(i,InitializationState::kInitialized);
    }
    for(std::size_t i=0;i<captured_nodes.size();++i) {
      captured_values[i]=captured_nodes[i]?values[captured_nodes[i]->value]:K::Language();
    }
    FlowNormalKinds result;
    // The projection consumes domains immediately. Transfer the prefix
    // without a second allocation. Truths outlive the solve in the graph,
    // so do not retain a potentially large fact tail in that result.
    values.resize(expressions);
    result.expressions=std::move(values);
    if(value_count==expressions) result.truths=std::move(truths);
    else result.truths.assign(truths.begin(),truths.begin()+expressions);
    result.captured_inputs=std::move(captured_values);
    if(completion) {
      // Only a private candidate can receive proofs directly. The standalone
      // analysis keeps its owned result and never writes to the input graph.
      RequireTree(!publish || (publish == &flow && read_completions.size() == events), Error::kOwnership);
      if (!publish) result.original_effects.resize(events);
      for(std::size_t i=0;i<events;++i) {
        const auto expression=flow.events[i].expression;
        const bool valid = expression && !nodes[event_offset + i].changed && !nodes[expression->value].changed;
        if (publish) {
          publish->events[i].read_completion = read_completions[i];
          publish->events[i].original_effect_valid = valid;
        } else result.original_effects[i] = valid;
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
      states.canonical.size() == states.states.size();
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
  return SolveFlowNormalKinds(tree,flow,{LiveBindingView{states.states},states.reachable,states.canonical,&states.writes,states.read_sources, &states.forwarding},
                              local,input,completion,initialization);
}
std::variant<FlowNormalKinds,TreeStructureError> SolveProjectionDomains(
    const FunctionTree& tree, RecoveryFlow& flow, const FlowValueStates& states,
    const FlowEffectInput& completion, const FlowInitializationProgram& initialization,
    const ProjectionEquations& prepared, ResultCoverage coverage) {
  if (!MatchesStates(tree, flow, states, &completion)) return TreeStructureError::kOwnership;
  return SolveFlowNormalKinds(tree, flow,
      {LiveBindingView{states.states}, states.reachable, states.canonical, &states.writes, states.read_sources, &states.forwarding},
      prepared.scratch, prepared.input, &completion, &initialization, &prepared, &flow, coverage);
}
}  // namespace abcd::source
