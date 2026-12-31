// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "exception_stage_recovery.h"

#include <algorithm>
#include <bit>
#include <limits>

#include "binding_initializer.h"
#include "binding_projection.h"
#include "flow_dominance.h"
#include "flow_motion.h"
#include "flow_definitions.h"
#include "flow_cycles.h"
#include "exception_copy_emission.h"
#include "forwarded_exclusion.h"
#include "flow_read_versions.h"
#include "recovery_projection.h"
#include "recovery_scratch.h"
#include "tree_print_trace.h"

namespace abcd::source {
std::vector<std::uint8_t> PrivateExceptionSnapshots(const FunctionTree& tree, const OriginalFlow& original) {
  const auto need = [](bool ok) { RequireTree(ok, TreeStructureError::kOwnership); };
  std::vector<std::uint8_t> private_snapshots;
  if (!original.exception_stages.empty() || !original.close_exception_stages.empty() ||
      !original.forwarded_exception_stages.empty() ||
      !original.enumeration_steps.assignments.empty() ||
      (original.iterations && !original.iterations->step_assignments.empty())) {
    private_snapshots.resize(tree.symbols.size());
    const auto private_stage = [&](ExprId assignment) {
      need(assignment.value < original.definitions.size());
      const auto* definition = original.definitions.Find(assignment);
      need(definition && definition->binding.value < tree.symbols.size());
      const auto& symbol = tree.symbols[definition->binding.value];
      need(symbol.kind == BindingKind::kCompilerTemporary &&
          symbol.temporary == TemporaryReason::kExceptionSnapshot);
      private_snapshots[definition->binding.value] = 1;
    };
    for (const auto& stage : original.exception_stages) private_stage(stage.assignment);
    for (const auto& stage : original.close_exception_stages) private_stage(stage.assignment);
    for (const auto& stage : original.forwarded_exception_stages) private_stage(stage.assignment);
    for (const auto assignment : original.enumeration_steps.assignments) private_stage(assignment);
    if (original.iterations) for (const auto assignment : original.iterations->step_assignments)
      private_stage(assignment);
  }
  return private_snapshots;
}

namespace {
using ResultStageBoundary = FlowResultStageBoundary;
// Result completion and its write may be the SAME flow point: queries see
// incoming state and definitions commit on outgoing edges. Keep both roles,
// including several independent completion groups sharing one physical point.
bool ResultStageCountsMatch(const RecoveryFlow& flow, std::vector<ResultStageBoundary>& rows) {
  if (rows.empty()) return true;
  const auto need = [](bool ok) { RequireTree(ok, TreeStructureError::kOwnership); };
  const auto key = [](const auto& row) { return std::pair{row.point, row.result}; };
  std::sort(rows.begin(), rows.end(), [&](const auto& a, const auto& b) { return key(a) < key(b); });
  std::size_t used = 0;
  for (const auto row : rows) {
    need(row.point.value < flow.events.size() && row.result.value < flow.events.size());
    need(!row.start || row.point == row.result);
    if (used && key(rows[used - 1]) == key(row)) {
      rows[used - 1].start |= row.start; rows[used - 1].write |= row.write;
    } else rows[used++] = row;
  }
  rows.resize(used);
  std::vector<FlowPoint> points;
  points.resize(rows.size());
  std::size_t count = 0;
  for (const auto& row : rows) {
    if (!count || points[count - 1] != row.point) points[count++] = row.point;
  }
  points.resize(count);
  const auto built = AnalyzeFlowBoundaryMotion(flow, points);
  if (const auto* error = std::get_if<TreeStructureError>(&built)) throw *error;
  const auto& motion = std::get<FlowMotion>(built);
  std::vector<std::size_t> ends;
  ends.resize(flow.events.size());
  const auto find = [&](std::optional<FlowPoint> point, FlowPoint group) -> const ResultStageBoundary* {
    if (!point) return nullptr;
    const auto wanted = std::pair{*point, group};
    const auto at = std::lower_bound(rows.begin(), rows.end(), wanted,
        [&](const auto& row, const auto& target) { return key(row) < target; });
    return at != rows.end() && key(*at) == wanted ? &*at : nullptr;
  };
  // A generated result-save enclosure is a universal chain of private writes.
  // Bidirectional histories reject skips, repetitions and nonterminating paths.
  // This checks execution count, not a claim that arbitrary code motion is safe.
  for (const auto& row : rows) {
    if (!motion.reachable[row.point.value]) continue;
    if (row.write && !row.start) {
      const auto* previous = find(motion.previous[row.point.value], row.result);
      if (!previous || motion.next[previous->point.value] != row.point) return false;
    }
    const auto* next = find(motion.next[row.point.value], row.result);
    const bool continues = next && next->write && !next->start && motion.previous[next->point.value] == row.point;
    if (row.start && !row.write && !continues) return false;
    if (row.write && !continues) ++ends[row.result.value];
  }
  for (const auto& row : rows) {
    if (row.start && motion.reachable[row.point.value] && ends[row.result.value] != 1) return false;
  }
  return true;
}
}  // namespace
bool PreservesYieldThrowRelay(const LegacyFlowProjection& projection, const OriginalYieldThrowRelay& relay) {
  // Only the verified synthetic catch may forward the exception. The
  // private flag write, payload read and guard must survive this proposal.
  const auto changed = [](auto values, auto id) {
    if (values.empty()) return false;
    RequireTree(id.value < values.size(), TreeStructureError::kOwnership);
    return bool(values[id.value]);
  };
  for (const auto statement : relay.statements) {
    if (changed(projection.omitted, statement) || changed(projection.initializers, statement) ||
        changed(projection.forwarded_values, statement) || changed(projection.statement_values, statement) ||
        changed(projection.undefined_stores, statement) || changed(projection.declaration_values, statement) ||
        changed(projection.declaration_completions, statement) || changed(projection.loop_declarations, statement)) return false;
  }
  for (const auto expression : relay.expressions) {
    if (changed(projection.replacements, expression) || changed(projection.transports, expression) ||
        changed(projection.read_literals, expression) ||
        changed(projection.read_sources, expression)) return false;
  }
  // Read substitutions address canonical storage slots. The expression
  // edits above are occurrence-specific and use a separate ID space.
  const BindingProjection bindings{projection.aliases, projection.storage, projection.read_bindings};
  for (const auto binding : {relay.flag, relay.caught}) {
    if (bindings.Storage(binding) != binding || bindings.Read(binding) != binding ||
        changed(projection.literals, binding)) return false;
  }
  return true;
}
bool IsPatternExceptionSave(const FunctionTree& tree, const OriginalFlow& flow,
                            const OriginalSourceDefinition& definition) {
  if (tree.symbols[definition.binding.value].temporary != TemporaryReason::kExceptionSnapshot) return false;
  const auto* saved = std::get_if<OriginalSavedDefinition>(&definition.origin);
  const auto* entry = saved ? std::get_if<analysis::OpId>(&saved->placement) : nullptr;
  if (!entry || entry->value >= flow.operations.size()) return false;
  const auto& operation = flow.operations[entry->value];
  const auto expression = operation.expression;
  if (!expression) return false;
  // A nested acquisition can also occur inside one native pattern. Its
  // snapshot needs the same dominating-value proof as a step or close.
  const auto& node = tree.expressions[expression->value].expression;
  if (std::holds_alternative<ArrayPatternExpr>(node)) return true;
  const auto* property = std::get_if<MemberExpr>(&node);
  // This only requests an equality proof for the save. The array surface
  // independently checks which named reads belong to its yielded element.
  return property && property->lookup == analysis::PropertyLookup::kObject && std::holds_alternative<NameId>(property->key);
}
std::vector<FlowStageBoundary> VerifyExceptionStageRecovery(RecoveryFlow& flow, const FunctionTree* tree, const LegacyFlowProjection* projection, FlowDominanceCache* topology,
    std::span<const FlowCloseFailureArrival> close_failures, std::span<const FlowOptionalId<ExprId>> projected_reads) {
  using Error = TreeStructureError;
  const OriginalStageCoverage* current = nullptr;
  const auto need = [&](bool ok) {
    if (ok) return;
    if (const auto* trace = TreePrintTrace::Active(); tree && trace &&
        trace->failure.site == TreePrintSite::kVariableProjection) {
      TreeLocation location{.method = tree->method};
      if (current) {
        location.operation = current->operation;
        location.edge = current->edge;
        location.expression = current->root;
        if (current->operation.value < flow.original->operations.size()) {
          const auto& operation = flow.original->operations[current->operation.value];
          location.block = operation.block;
          if (operation.origin.value < tree->origins.size())
            if (const auto* origin = std::get_if<OriginalSite>(&tree->origins[operation.origin.value])) {
              location.working_pc = origin->pc;
              location.pc = origin->original.value_or(origin->pc);
            }
        }
      }
      PrintObligation(TreeObligation::kCatchStaging, location, tree->owner);
    }
    throw Error::kOwnership;
  };
  const auto* steps = flow.original && flow.original->iterations &&
      !flow.original->iterations->view.step_stages.demands.empty() ? &*flow.original->iterations : nullptr;
  const auto* enumeration = flow.original && !flow.original->enumeration_steps.plan.demands.empty() ?
      &flow.original->enumeration_steps : nullptr;
  const auto omitted_guards = flow.original && flow.original->iterations ?
      std::span(flow.original->iterations->view.omitted_guard_saves) : std::span<const analysis::OpId>{};
  std::vector<ExprId> pattern_saves;
  if (flow.original && flow.original->has_array_patterns && tree) {
    for (const auto& definition : flow.definitions) {
      if (!definition.write || !definition.original ||
          !IsPatternExceptionSave(*tree, *flow.original, *definition.original)) continue;
      const auto& binding = flow.bindings[definition.binding.value];
      if (binding.exposure != FlowBindingExposure::kPrivate || binding.MayBeChangedByUserCode()) continue;
      if (pattern_saves.size() == pattern_saves.capacity()) {
        const auto old = pattern_saves.capacity();
        const auto next = old ? old + std::min(old, flow.definitions.size() - old) : 1;
        pattern_saves.reserve(next);
      }
      pattern_saves.push_back(*definition.write);
    }
  }
  if (!flow.original || (flow.original->exception_stages.empty() &&
      flow.original->close_exception_stages.empty() && flow.original->forwarded_exception_stages.empty() &&
      !steps && !enumeration && omitted_guards.empty() && pattern_saves.empty())) return {};
  // Index the shared typed route proof once for every staging consumer.
  // Conditional exclusions still depend on their checked input provenance.
  struct OriginalExitIndex { std::uint32_t value; };
  std::vector<FlowOptionalId<OriginalExitIndex>> exits;
  exits.resize(flow.original->operations.size());
  need(flow.original_exceptions.size() == flow.original->exceptional_exits.size() &&
      flow.original_exceptions.size() <= UINT32_MAX);
  for (std::uint32_t i = 0; i < flow.original_exceptions.size(); ++i) {
    const auto operation = flow.original->exceptional_exits[i].op;
    need(operation.value < exits.size() && !exits[operation.value]);
    exits[operation.value] = OriginalExitIndex{i};
    const auto& route = flow.original_exceptions[i];
    if (!route) continue;
    if (const auto* number = std::get_if<FlowExcludedNumberFailure>(&*route)) {
      const auto input = FindFlowOriginalNumberIdentity(flow, operation);
      need(input && input->expression == number->value && input->input == number->input);
    } else if (const auto* guard = std::get_if<FlowExcludedGuardFailure>(&*route)) {
      const auto input = FindFlowOriginalGuard(flow, operation);
      need(input && input->expression == guard->value && input->entry == guard->input);
    }
  }
  const auto exclusion_target = [](const FlowOriginalFailure& route) -> std::optional<FlowPoint> {
    if (const auto* number = std::get_if<FlowExcludedNumberFailure>(&route)) return number->target;
    if (const auto* guard = std::get_if<FlowExcludedGuardFailure>(&route)) return guard->target;
    return {};
  };
  FlowDominanceCache local(flow);
  const auto& order = (topology ? *topology : local).For(flow);
  const auto saved_receiver_read = [&](const FlowDefinition& definition) -> std::optional<FlowPoint> {
    if (!tree || tree->callable != CallableKind::kDerivedConstructor || !definition.original ||
        !std::holds_alternative<OriginalSavedDefinition>(definition.original->origin)) return {};
    const auto input = definition.original->input;
    if (definition.value != input || input.value >= tree->expressions.size() ||
        input.value >= flow.actions.size() || !flow.actions[input.value]) return {};
    const auto* receiver = std::get_if<ThisExpr>(&tree->expressions[input.value].expression);
    const auto& action = *flow.actions[input.value];
    const auto& event = flow.events[action.before.value];
    if (!receiver || receiver->owner != tree->owner || event.kind != FlowEventKind::kEvaluation ||
        event.expression != input || event.definition || event.carried_intrinsic ||
        !order.Dominates(action.normal, definition.point)) return {};
    const auto incoming = flow.events[action.normal.value].incoming;
    if (!incoming) return {};
    const auto& edge = flow.edges[*incoming];
    if (edge.incoming || edge.from != action.before || !edge.active ||
        edge.completion != FlowCompletion::kNormal) return {};
    return action.before;
  };
  std::vector<std::optional<FlowDefinitionId>> definitions;
  definitions.resize(flow.expressions.size());
  bool has_result_stages = false;
  for (const auto& stage : flow.original->exception_stages) {
    if (stage.assignment.value >= flow.original->definitions.size()) continue;
    const auto* definition = flow.original->definitions.Find(stage.assignment);
    has_result_stages |= definition && std::holds_alternative<OriginalResultDefinition>(definition->origin);
  }
  struct Saved { ExprId input; SymbolId binding; FlowDefinitionId definition; };
  std::vector<Saved> saved;
  saved.reserve(flow.definitions.size());
  struct Expected { LiveBinding query; FlowDefinitionId definition; };
  std::vector<Expected> expected_states;
  std::vector<LiveBinding> state_queries;
  const auto close_arrivals = [&](std::uint32_t exit) {
    return std::ranges::equal_range(close_failures, exit, {}, &FlowCloseFailureArrival::exit);
  };
  auto demand = flow.original->exception_stages.size() + flow.original->close_exception_stages.size() +
      flow.original->forwarded_exception_stages.size();
  if (!close_failures.empty()) for (const auto& stage : flow.original->exception_stages) {
    need(stage.operation.value < exits.size());
    const auto exit = exits[stage.operation.value];
    if (!exit) continue;
    const auto count = close_arrivals(exit->value).size();
    if (count > 1) {
      need(demand <= std::numeric_limits<std::size_t>::max() - (count - 1));
      demand += count - 1;
    }
  }
  expected_states.resize(demand);
  const auto step_demands = (steps ? steps->view.step_stages.demands.size() : 0) +
      (enumeration ? enumeration->plan.demands.size() : 0);
  need(demand <= std::numeric_limits<std::size_t>::max() - step_demands - pattern_saves.size());
  state_queries.resize(demand + step_demands + pattern_saves.size());
  for (const auto guard : omitted_guards) {
    need(guard.value < exits.size() && exits[guard.value].has_value());
    const auto& original = flow.original_exceptions[exits[guard.value]->value];
    need(original && std::holds_alternative<FlowExcludedGuardFailure>(*original));
  }
  std::size_t state_count = 0;
  for (std::size_t d = 0; d < flow.definitions.size(); ++d) {
    const auto& definition = flow.definitions[d];
    if (definition.original && (std::holds_alternative<OriginalSavedDefinition>(definition.original->origin) ||
        (has_result_stages && std::holds_alternative<OriginalResultDefinition>(definition.original->origin))))
      saved.push_back({definition.original->input, definition.original->binding, FlowDefinitionId{static_cast<std::uint32_t>(d)}});
    if (definition.write) {
      need(!definitions[definition.write->value]);
      definitions[definition.write->value] = FlowDefinitionId{static_cast<std::uint32_t>(d)};
    }
  }
  if (tree && tree->callable == CallableKind::kDerivedConstructor) {
    struct ReceiverPoint { FlowPoint point; bool commit; };
    auto& scratch = *std::pmr::new_delete_resource();
    std::pmr::vector<ReceiverPoint> points(&scratch);
    for (const auto& row : saved) {
      const auto& definition = flow.definitions[row.definition.value];
      if (const auto read = saved_receiver_read(definition)) {
        points.push_back({*read, false});
        points.push_back({definition.point, true});
      }
    }
    const auto position = [&](FlowPoint point) -> const analysis::DominatorNode& {
      return order.Tree().nodes[point.value];
    };
    std::sort(points.begin(), points.end(), [&](const auto& left, const auto& right) {
      return position(left.point).begin < position(right.point).begin;
    });
    // BindThisValue cannot replace an initialized receiver. After a saved
    // read succeeded, subsequent direct reads in its dominance interval
    // cannot throw. A failing construction or first read contributes no
    // commit on its exceptional path. Keep the original topology and let the
    // existing completion solver retire these infeasible throw edges.
    std::uint32_t end = 0;
    for (const auto& point : points) {
      const auto& node = position(point.point);
      if (!node.begin) continue;
      if (point.commit) end = std::max(end, node.end);
      else if (node.begin < end) flow.events[point.point.value].initialized_receiver_read = true;
    }
  }
  const auto saved_key = [](const Saved& row) { return std::pair{row.input, row.binding}; };
  std::sort(saved.begin(), saved.end(), [&](const auto& a, const auto& b) { return saved_key(a) < saved_key(b); });
  using BoundaryKind = FlowStageBoundaryKind;
  struct Boundary { ExprId root; BoundaryKind kind; };
  std::vector<std::optional<Boundary>> boundaries;
  std::vector<FlowPoint> queries;
  boundaries.resize(flow.events.size()); queries.resize(flow.events.size());
  std::vector<ResultStageBoundary> result_boundaries;
  std::vector<std::uint8_t> normal_writes;
  if (has_result_stages) {
    constexpr std::size_t kResultBoundaries = 2; // Normal completion and the successful write.
    const auto count = flow.original->exception_stages.size();
    result_boundaries.reserve(count * kResultBoundaries);
    normal_writes.resize(flow.definitions.size());
  }
  std::size_t query_count = 0;
  const auto boundary = [&](FlowPoint point, ExprId root, BoundaryKind kind) {
    auto& previous = boundaries[point.value];
    if (previous) need(previous->root == root && previous->kind == kind);
    else { previous = Boundary{root, kind}; queries[query_count++] = point; }
  };
  // Current source expression evaluation is indivisible by statements. With a
  // private slot, its dominating prefix write and the reaching definition
  // at each throw prove the exact snapshot, including resume-throw ports. The
  // owner comes from current flow, including trial projections, not raw PCs.
  // Shared sparse liveness/definition queries avoid per-copy graph traversals.
  for (const auto& stage : flow.original->exception_stages) {
    current = &stage;
    need(stage.assignment.value < definitions.size());
    need(stage.edge.value < flow.original->edges.size());
    const auto& edge = flow.original->edges[stage.edge.value];
    need(edge.kind == analysis::FlowEdgeKind::kException && edge.target == stage.handler &&
        edge.source.value < flow.original->phases.size() &&
        flow.original->phases[edge.source.value].operation == stage.operation);
    need(stage.operation.value < exits.size());
    const auto& operation = flow.original->operations[stage.operation.value];
    const auto exit_index = exits[stage.operation.value];
    const auto* route = exit_index && flow.original_exceptions[exit_index->value]
        ? &*flow.original_exceptions[exit_index->value] : nullptr;
    // A verified excluded throw has no source action or incoming snapshot.
    // Other throw sites sharing the same saved definition still have rows.
    if (route && IsUnconditionalExceptionExclusion(*route)) continue;
    if (const auto target = route ? exclusion_target(*route) : std::nullopt) {
      const auto handler = FindOriginalPhase(flow, stage.handler, analysis::ExceptionPhase::kCatch);
      need(handler && target == *handler);
      if (const auto& guard = operation.evidence.Read().initialized_guard) {
        need(guard->load.value < flow.original_actions.size());
        const auto& read = flow.original_actions[guard->load.value];
        need(read && read->exceptions.thrown == *handler && !read->exceptions.finalizer);
        // The handler proof still names the physical GetValue after the
        // guard's own throw is excluded. Cleanup must keep that occurrence.
        const auto source = FindOriginalResult(*flow.original, guard->load);
        need(source.has_value());
        RetainOriginalEvaluation(flow, source->expression);
      }
      // An erased guard has no independent source throw port. Its checked
      // read can occur before this save. Any real throw sharing the save still
      // has its own coverage row and must prove the reaching definition.
      continue;
    }
    auto id = definitions[stage.assignment.value];
    const auto* expected = flow.original->definitions.Find(stage.assignment); need(expected != nullptr);
    if (!id) {
      const auto wanted = std::pair{expected->input, expected->binding};
      const auto begin = std::lower_bound(saved.begin(), saved.end(), wanted,
          [&](const auto& a, auto b) { return saved_key(a) < b; });
      const auto end = std::upper_bound(begin, saved.end(), wanted,
          [&](auto a, const auto& b) { return a < saved_key(b); });
      need(end - begin == 1); id = begin->definition;
    }
    const auto& definition = flow.definitions[id->value];
    need(definition.original != nullptr);
    const auto* normal = std::get_if<OriginalResultDefinition>(&expected->origin);
    std::optional<FlowPoint> completed;
    if (normal) {
      const auto* physical = std::get_if<OriginalResultDefinition>(&definition.original->origin);
      need(physical && physical->operation == normal->operation && physical->value == normal->value &&
          definition.value == physical->operand && stage.entry == normal->operation && stage.root == expected->input);
      const auto result = FindFlowOriginalResult(flow, normal->operation);
      need(result && result->commit && result->value == normal->value && result->expression == expected->input &&
          result->expression == definition.original->input && definition.original->binding == expected->binding);
      completed = flow.original_results[normal->operation.value]->normal;
      need(order.Dominates(*completed, definition.point));
      normal_writes[id->value] = 1;
      result_boundaries.push_back({*completed, *completed, true, false});
      result_boundaries.push_back({definition.point, *completed, false, true});
    } else if (!stage.entry) {
      const auto* original = std::get_if<OriginalSavedDefinition>(&expected->origin);
      const auto* physical = std::get_if<OriginalSavedDefinition>(&definition.original->origin);
      const auto invocation = [](const OriginalSavedDefinition* saved) {
        const auto* source = saved ? std::get_if<analysis::IncomingKey>(&saved->placement) : nullptr;
        return source && std::holds_alternative<analysis::MethodEntryKey>(*source);
      };
      need(invocation(original) && invocation(physical) && expected->binding == definition.original->binding &&
          SameStageOperand(original->operand, physical->operand) && stage.root == expected->input);
    } else {
      const auto* physical = std::get_if<OriginalSavedDefinition>(&definition.original->origin);
      const auto* original = std::get_if<OriginalSavedDefinition>(&expected->origin);
      need(physical && original);
      const auto* physical_entry = std::get_if<analysis::OpId>(&physical->placement);
      const auto* original_entry = std::get_if<analysis::OpId>(&original->placement);
      need(physical_entry && original_entry && *original_entry == stage.entry &&
          *physical_entry == *original_entry && SameStageOperand(physical->operand, original->operand));
    }
    const auto& binding = flow.bindings[definition.binding.value];
    need(binding.exposure == FlowBindingExposure::kPrivate && !binding.MayBeChangedByUserCode());
    need(stage.operation.value < flow.original_actions.size());
    auto action = flow.original_actions[stage.operation.value];
    if (const auto* region = FindOriginalActionRegion(*flow.original, stage.operation)) {
      const auto id = flow.original->action_region_members[stage.operation.value];
      need(id && id->value < flow.original_regions.size());
      if (const auto native = flow.original_regions[id->value]) {
        action = FlowOriginalAction{native->before, native->normal, native->exceptions};
        // This read owns the physical port for the snapshot proof. Even an
        // inert read must survive cleanup while the proof consumes the port.
        RetainOriginalEvaluation(flow, region->expression);
      }
    } else if (const auto& guard = flow.original->operations[stage.operation.value].evidence.Read().initialized_guard) {
      // The existing guard correspondence locates its checked native GetValue;
      // neither a lexical anchor nor an initialized spelling supplies a port.
      const auto read = FindFlowOriginalGuard(flow, stage.operation);
      need(read.has_value());
      RetainOriginalEvaluation(flow, read->expression);
      action = flow.original_actions[guard->load.value];
    } else if (action && operation.intrinsic_expression) {
      // The save and its enclosing expression do not identify every
      // throwing operand. Keep the actual observation for the next
      // projection even when truth analysis can prune its arm.
      RetainOriginalEvaluation(flow, *operation.intrinsic_expression);
    }
    const auto handler = FindOriginalPhase(flow, stage.handler, analysis::ExceptionPhase::kCatch);
    need(handler.has_value());
    FlowPoint before;
    if (action) {
      const auto* exception = route ? std::get_if<FlowOriginalException>(route) : nullptr;
      const bool forwarded = exception && exception->yield_relay == action->exceptions.thrown &&
          exception->before == action->before && exception->thrown == *handler;
      need(!action->exceptions.finalizer && (action->exceptions.thrown == *handler || forwarded));
      before = action->before;
    } else {
      // A result saved at its Commit can be read by an outer handler after a
      // private close failure. Consume every checked close entry instead of
      // assigning the original exit an independent source action.
      need(normal && exit_index);
      const auto exit = exit_index->value;
      need(flow.original->exceptional_exits[exit].handler &&
          flow.original->exceptional_exits[exit].handler->entry == stage.handler);
      const auto arrivals = close_arrivals(exit);
      if (!arrivals.empty()) {
        for (const auto& arrival : arrivals) {
          need(arrival.entry && order.Dominates(definition.point, *arrival.entry));
          const LiveBinding query{*arrival.entry, definition.binding};
          state_queries[state_count] = query;
          expected_states[state_count++] = {query, *id};
        }
        continue;
      }
      const auto* close = route ? std::get_if<FlowIterationException>(route) : nullptr;
      need(close && close->kind == FlowIterationFailureKind::kPrivate && close->original_exit == exit &&
          close->thrown == *handler && close->before.has_value());
      before = *close->before;
    }
    need(order.Dominates(definition.point, before));
    if (!normal && stage.entry) {
      need(stage.root.value < flow.expressions.size());
      const auto owner = flow.ExpressionOwner(stage.root); need(owner.has_value());
      need(flow.events[before.value].owner == owner);
      need(stage.root.value < flow.expressions.size());
      // A checked tail runs after the original operands' evaluation, before
      // the invocation or definition itself. A prefix still precedes its RHS.
      auto entry = flow.expressions[stage.root.value];
      if (stage.after_operands) {
        if (stage.entry == stage.operation) entry = before;
        else {
          need(stage.entry->value < flow.original_actions.size());
          const auto& port = flow.original_actions[stage.entry->value];
          need(port.has_value());
          entry = port->before;
        }
      }
      need(order.Dominates(definition.point, entry));
      boundary(definition.point, stage.root, BoundaryKind::kStage);
      boundary(entry, stage.root, BoundaryKind::kExpression);
    }
    // Current statement ownership may contain several sequential saves after
    // snapshot forwarding. Query the exact incoming definition at each throw,
    // rather than assuming one write per enclosing expression statement.
    const LiveBinding query{before, definition.binding};
    state_queries[state_count] = query;
    expected_states[state_count++] = {query, *id};
  }
  current = nullptr;
  for (const auto& row : flow.original->forwarded_exception_stages) {
    const auto& stage = row.placement;
    need(stage.edge.value < flow.original->edges.size() && stage.operation.value < exits.size() &&
        exits[stage.operation.value].has_value());
    const auto& edge = flow.original->edges[stage.edge.value];
    need(edge.kind == analysis::FlowEdgeKind::kException && edge.source.value < flow.original->phases.size() &&
        flow.original->phases[edge.source.value].operation == stage.operation);
    const auto exit = exits[stage.operation.value]->value;
    const auto& failure = flow.original_exceptions[exit];
    need(failure.has_value());
    const auto handler = FindOriginalPhase(flow, stage.handler, analysis::ExceptionPhase::kCatch);
    need(handler.has_value());
    if (IsUnconditionalExceptionExclusion(*failure)) continue;
    if (const auto* guard = std::get_if<FlowExcludedGuardFailure>(&*failure)) {
      need(guard->target == *handler);
      continue;
    }
    const auto* actual = std::get_if<FlowForwardedException>(&*failure);
    need(actual && actual->exit.value == exit && actual->handler == edge.target && actual->thrown == *handler);
    need(row.assignment.value < definitions.size() && definitions[row.assignment.value].has_value() &&
        row.assignment.value < flow.original->definitions.size());
    const auto id = *definitions[row.assignment.value];
    const auto& definition = flow.definitions[id.value];
    const auto* saved = definition.original ? std::get_if<OriginalSavedDefinition>(&definition.original->origin) : nullptr;
    const auto* original = flow.original->definitions.Find(row.assignment);
    const auto* expected = original ? std::get_if<OriginalSavedDefinition>(&original->origin) : nullptr;
    const auto* entry = saved ? std::get_if<analysis::OpId>(&saved->placement) : nullptr;
    const auto* expected_entry = expected ? std::get_if<analysis::OpId>(&expected->placement) : nullptr;
    const auto& binding = flow.bindings[definition.binding.value];
    need(entry && *entry == stage.operation && expected_entry && *entry == *expected_entry &&
        SameStageOperand(saved->operand, expected->operand) && definition.original->binding == original->binding &&
        binding.exposure == FlowBindingExposure::kPrivate &&
        !binding.MayBeChangedByUserCode() && order.Dominates(definition.point, actual->before));
    const LiveBinding query{actual->before, definition.binding};
    state_queries[state_count] = query;
    expected_states[state_count++] = {query, id};
  }
  const auto close_before = [&](ControlId unit) -> std::optional<FlowPoint> {
    need(flow.original->iterations.has_value());
    const auto& iterations = *flow.original->iterations;
    need(unit.value < iterations.view.close_stages.entries.size());
    const auto close = iterations.view.StageEntry(unit);
    const auto& edge = flow.original->edges[close.edge.value];
    if (edge.kind == analysis::FlowEdgeKind::kException) {
      const auto op = flow.original->phases[edge.source.value].operation;
      need(op && op->value < exits.size() && exits[op->value]);
      const auto& failure = flow.original_exceptions[exits[op->value]->value];
      need(failure.has_value());
      if (std::holds_alternative<FlowExcludedNumberFailure>(*failure) ||
          std::holds_alternative<FlowExcludedGuardFailure>(*failure) ||
          IsUnconditionalExceptionExclusion(*failure)) return {};
      if (!iterations.view.closes[unit.value]) {
        if (const auto* owner = std::get_if<analysis::TryId>(&close.dispatch)) {
          const auto* actual = std::get_if<FlowForwardedException>(&*failure);
          const auto exit = exits[op->value]->value;
          const auto& forwarding = iterations.view.forwarding.exits;
          need(actual && actual->exit.value == exit && actual->handler == edge.target &&
              exit < forwarding.size() && forwarding[exit] == *owner);
          return actual->before;
        }
        // Recovery resolves the qualified bypass to the original action's
        // retained handler before checking the reaching definition here.
        if (const auto* actual = std::get_if<FlowOriginalException>(&*failure)) return actual->before;
        const auto* step = std::get_if<FlowIterationException>(&*failure);
        const auto member = iterations.operations[op->value];
        need(step && step->kind == FlowIterationFailureKind::kStep && step->before &&
             step->original_exit == exits[op->value]->value && member && member->protocol == step->protocol);
        return step->before;
      }
      const auto protocol = std::get<IteratorProtocolId>(close.dispatch);
      const auto* actual = std::get_if<FlowIterationException>(&*failure);
      need(actual && actual->original_exit == exits[op->value]->value && actual->before);
      if (actual->protocol != protocol) {
        // An inner iterator event can fail before its own close is active.
        // Verify the actual exception target enters the certified outer close.
        const auto member = iterations.operations[op->value];
        need(member && member->protocol == actual->protocol && actual->kind == FlowIterationFailureKind::kStep);
        const auto statement = iterations.statements[protocol.value];
        need(statement.value < flow.iterations.size() && flow.iterations[statement.value]);
        const auto outer = flow.iterations[statement.value]->throw_close;
        need(outer < flow.iteration_closes.size() && actual->thrown == flow.iteration_closes[outer].entry);
      }
      return actual->before;
    }
    need(unit.value < iterations.closes.size() && iterations.closes[unit.value]);
    const auto statement = *iterations.closes[unit.value];
    need(statement.value < flow.statements.size());
    return flow.statements[statement.value];
  };
  for (const auto& stage : flow.original->close_exception_stages) {
    const auto before = close_before(stage.unit);
    if (!before) continue;
    const auto close = flow.original->iterations->view.StageEntry(stage.unit);
    const auto& edge = flow.original->edges[close.edge.value];
    need(stage.assignment.value < definitions.size());
    const auto id = definitions[stage.assignment.value];
    need(id.has_value());
    const auto& definition = flow.definitions[id->value];
    const auto* expected_definition = flow.original->definitions.Find(stage.assignment);
    need(definition.original && expected_definition);
    const auto* saved = std::get_if<OriginalSavedDefinition>(&definition.original->origin);
    const auto* expected = std::get_if<OriginalSavedDefinition>(&expected_definition->origin);
    need(saved && expected && SameStageOperand(saved->operand, expected->operand));
    if (edge.kind == analysis::FlowEdgeKind::kException) {
      const auto* placement = std::get_if<analysis::OpId>(&saved->placement);
      const auto* original_entry = std::get_if<analysis::OpId>(&expected->placement);
      need(placement && original_entry && stage.entry == *placement && *original_entry == *placement);
    } else {
      const auto* incoming = std::get_if<analysis::IncomingKey>(&saved->placement);
      const auto* placement = incoming ? std::get_if<analysis::EdgeId>(incoming) : nullptr;
      need(placement && *placement == close.edge);
    }
    const auto& binding = flow.bindings[definition.binding.value];
    need(binding.exposure == FlowBindingExposure::kPrivate && !binding.MayBeChangedByUserCode());
    need(order.Dominates(definition.point, *before));
    const LiveBinding query{*before, definition.binding};
    state_queries[state_count] = query;
    expected_states[state_count++] = {query, *id};
  }
  // Correspondence precedes the joint initialization solve. Count proofs use
  // its executable completions, just like before-expression stage counts.
  flow.result_stage_boundaries = std::move(result_boundaries);
  expected_states.resize(state_count);
  struct StepExpected {
    LiveBinding query;
    std::uint32_t slot;
    std::optional<FlowDefinitionId> entry_save;
  };
  std::vector<StepExpected> step_expected;
  std::vector<std::optional<std::uint32_t>> step_writes;
  if (step_demands) {
    step_writes.resize(flow.definitions.size());
    step_expected.resize(step_demands);
  }
  std::uint32_t slot_base = 0;
  std::size_t step_count = 0;
  const auto stage_steps = [&](const LoopStepStages& plan, std::span<const ExprId> setup_assignments,
      std::span<const ExprId> assignments, bool enumeration_protocol) {
    need(setup_assignments.size() == plan.slots.size() && assignments.size() == plan.assignment_count &&
        plan.slots.size() <= UINT32_MAX - slot_base);
    std::vector<FlowDefinitionId> setup;
    setup.resize(plan.slots.size());
    const auto assign = [&](ExprId expression, std::uint32_t slot) {
      need(expression.value < definitions.size() && definitions[expression.value]);
      const auto id = *definitions[expression.value];
      const auto& definition = flow.definitions[id.value];
      need(!step_writes[id.value] && definition.original &&
          flow.bindings[definition.binding.value].exposure == FlowBindingExposure::kPrivate);
      step_writes[id.value] = slot_base + slot;
      return id;
    };
    for (std::uint32_t i = 0; i < plan.slots.size(); ++i) {
      setup[i] = assign(setup_assignments[i], i);
    }
    for (std::uint32_t i = 0; i < plan.edges.size(); ++i) {
      const auto edge = plan.edges[i];
      for (std::uint32_t j = 0; j < edge.count; ++j) {
        const auto slot = edge.first_slot + j;
        const auto& definition = flow.definitions[assign(assignments[edge.first_assignment + j], slot).value];
        const auto* saved = std::get_if<OriginalSavedDefinition>(&definition.original->origin);
        const auto* incoming = saved ? std::get_if<analysis::IncomingKey>(&saved->placement) : nullptr;
        const auto* original_edge = incoming ? std::get_if<analysis::EdgeId>(incoming) : nullptr;
        const auto value = plan.slots[slot].repeat_value;
        need(value && definition.binding == flow.definitions[setup[slot].value].binding &&
            original_edge && original_edge->value == i &&
            SameStageOperand(saved->operand, *value));
      }
    }
    for (std::size_t i = 0; i < plan.demands.size(); ++i) {
      const auto& row = plan.demands[i];
      const auto& stage = row.placement;
      need(stage.edge.value < flow.original->edges.size());
      const auto& edge = flow.original->edges[stage.edge.value];
      need(edge.kind == analysis::FlowEdgeKind::kException && edge.target == stage.handler &&
          flow.original->phases[edge.source.value].operation == stage.operation);
      FlowPoint before;
      if (row.close) {
        need(!enumeration_protocol && flow.original->iterations.has_value());
        const auto& closes = flow.original->iterations->view.closes;
        need(row.close->value < closes.size() && closes[row.close->value] &&
            closes[row.close->value]->edge == stage.edge && plan.slots[row.slot].setup == LoopStepSave::kClose);
        const auto action = close_before(*row.close);
        if (!action) continue;
        before = *action;
      } else if (enumeration_protocol) {
        const auto handler = FindOriginalPhase(flow, stage.handler, analysis::ExceptionPhase::kCatch);
        need(handler.has_value());
        need(stage.operation.value < exits.size() && exits[stage.operation.value]);
        const auto& route = flow.original_exceptions[exits[stage.operation.value]->value];
        const auto* action = route ? std::get_if<FlowOriginalException>(&*route) : nullptr;
        need(action && action->thrown == *handler);
        before = action->before;
      } else {
        const auto handler = FindOriginalPhase(flow, stage.handler, analysis::ExceptionPhase::kCatch);
        need(handler.has_value());
        const auto& action = flow.original_actions[stage.operation.value];
        need(action && action->exceptions.thrown == *handler && !action->exceptions.finalizer);
        before = action->before;
      }
      const auto entry = setup[row.slot];
      const LiveBinding query{before, flow.definitions[entry.value].binding};
      step_expected[step_count++] = {query, slot_base + row.slot,
          plan.slots[row.slot].repeat_value ? std::nullopt : std::optional{entry}};
      state_queries[state_count++] = query;
    }
    slot_base += static_cast<std::uint32_t>(plan.slots.size());
  };
  if (steps) stage_steps(steps->view.step_stages, steps->step_setup_assignments, steps->step_assignments, false);
  if (enumeration) stage_steps(enumeration->plan, enumeration->setup_assignments, enumeration->assignments, true);
  step_expected.resize(step_count);
  if (!pattern_saves.empty()) {
    std::ranges::sort(pattern_saves, [&](ExprId a, ExprId b) { return a < b; });
  }
  state_queries.resize(state_count + pattern_saves.size());
  for (std::size_t i = 0; i < pattern_saves.size(); ++i) {
    const auto& definition = flow.definitions[definitions[pattern_saves[i].value]->value];
    state_queries[state_count + i] = {definition.point, definition.binding};
  }
  auto live_built = AnalyzeFlowLiveness(flow, state_queries);
  if (const auto* error = std::get_if<Error>(&live_built)) throw *error;
  const auto& live = std::get<FlowLiveness>(live_built);
  enum class QueryAvailability : std::uint8_t { kOptional, kRequired, kUnavailable };
  std::vector<QueryAvailability> queried; queried.resize(flow.bindings.size());
  for (const auto query : std::span(state_queries).first(state_count)) {
    queried[query.binding.value] = QueryAvailability::kRequired;
  }
  for (const auto query : live.unavailable) {
    need(queried[query.binding.value] != QueryAvailability::kRequired);
    queried[query.binding.value] = QueryAvailability::kUnavailable;
  }
  FlowDefinitionQueries reaching(flow, live, state_queries);
  const auto less = [&](const Expected& a, const Expected& b) { return a.query < b.query; };
  // A verified save inside an expression can refresh an enclosing snapshot,
  // just as a projected close store can refresh a loop snapshot. A second
  // definition is equivalent only when both capture the same runtime value.
  std::optional<FlowCycles> cycles;
  const auto cyclic_points = [&]() -> const std::vector<std::uint8_t>& {
    if (!cycles) {
      auto built = AnalyzeFlowCycles(flow);
      if (const auto* error = std::get_if<Error>(&built)) throw *error;
      cycles = std::get<FlowCycles>(std::move(built));
    }
    return cycles->cyclic;
  };
  const auto read_expression = [&](const FlowDefinition& definition) -> std::optional<ExprId> {
    if (!definition.original) return {};
    const auto input = definition.original->input;
    if (input.value >= flow.actions.size()) return {};
    if (flow.actions[input.value]) return input;
    if (input.value >= projected_reads.size() || !projected_reads[input.value] ||
        definition.value != input) return {};
    const auto current = *projected_reads[input.value];
    if (current.value >= flow.actions.size() || !flow.actions[current.value]) return {};
    const auto before = flow.actions[current.value]->before;
    const auto& event = flow.events[before.value];
    // The builder already resolved the value's replacement chain. Require
    // the read that ran for this save, and still check the captured version.
    if (event.kind != FlowEventKind::kRead || event.expression != current ||
        !order.Dominates(flow.expressions[input.value], before) ||
        !order.Dominates(before, definition.point)) return {};
    return current;
  };
  const auto input_read = [&](const FlowDefinition& definition) -> std::optional<LiveBinding> {
    const auto input = read_expression(definition);
    if (!input) return {};
    const auto point = flow.actions[input->value]->before;
    const auto read = flow.events[point.value].read;
    if (!read) return {};
    return LiveBinding{point, *read};
  };
  const auto reaching_definition = [&](LiveBinding read) -> std::optional<FlowDefinitionId> {
    const auto range = reaching.At(read);
    return range.size() == 1 ? std::optional{range.front().definition} : std::nullopt;
  };
  const auto input_definition = [&](const FlowDefinition& definition) -> std::optional<FlowDefinitionId> {
    const auto read = input_read(definition);
    return read ? reaching_definition(*read) : std::nullopt;
  };
  const auto canonical = [&](const analysis::ValueOperand& operand) -> analysis::ValueOperand {
    const auto* value = std::get_if<analysis::ValueId>(&operand);
    if (!value || flow.original->CanonicalValues().empty()) return operand;
    return flow.original->CanonicalValues()[value->value];
  };
  const auto input_literal = [&](const FlowDefinition& definition) -> std::optional<PrimitiveId> {
    if (!tree || !projection || !definition.original) return {};
    const auto input = definition.original->input;
    if (input.value >= tree->expressions.size()) return {};
    const auto* symbol = std::get_if<SymbolExpr>(&tree->expressions[input.value].expression);
    return symbol ? projection->ReadLiteral(input, symbol->symbol) : std::nullopt;
  };
  const auto result_read = [&](FlowDefinitionId id) -> std::optional<LiveBinding> {
    if (normal_writes.empty() || !normal_writes[id.value]) return {};
    const auto& definition = flow.definitions[id.value];
    // A normal-result save can be a physical read of a retained binding.
    // An expression whose first operand is a read does not yield that read.
    if (definition.value != definition.original->input) return {};
    const auto read = input_read(definition);
    if (!read || flow.events[read->point.value].expression != read_expression(definition)) return {};
    return read;
  };
  std::optional<SnapshotReadVersions> versions;
  auto& alias_scratch = *std::pmr::new_delete_resource();
  std::pmr::vector<FlowOptionalId<FlowPoint>> read_roots(&alias_scratch);
  std::pmr::vector<FlowPoint> aliases(&alias_scratch);
  const auto visible_copy_root = [&](LiveBinding read) {
    if (read_roots.empty()) {
      read_roots.resize(flow.events.size());
    }
    aliases.clear();
    while (true) {
      if (const auto root = read_roots[read.point.value]) {
        read = {*root, *flow.events[root->value].read};
        break;
      }
      aliases.push_back(read.point);
      const auto id = reaching_definition(read);
      if (!id || flow.bindings[read.binding.value].MayBeChangedByUserCode()) break;
      const auto& definition = flow.definitions[id->value];
      const auto input = input_read(definition);
      if (!definition.copy || !input || definition.copy != input->binding ||
          definition.value != definition.original->input ||
          input->point == read.point || !order.Dominates(input->point, definition.point) ||
          !order.Dominates(definition.point, read.point)) break;
      read = *input;
    }
    for (const auto point : aliases) { read_roots[point.value] = read.point; }
    return read;
  };
  const auto preserved = [&](LiveBinding from, LiveBinding to) {
    if (from.binding != to.binding) return false;
    if (!versions) {
      std::vector<std::uint8_t> bindings;
      bindings.resize(flow.bindings.size());
      for (std::uint32_t i = 0; i < flow.definitions.size(); ++i) {
        const auto& candidate = flow.definitions[i];
        const auto read = candidate.original && (candidate.copy ||
            std::holds_alternative<OriginalSavedDefinition>(candidate.original->origin))
            ? input_read(candidate) : result_read({i});
        if (read) bindings[read->binding.value] = 1;
      }
      versions.emplace(flow, live, bindings);
      std::vector<std::uint8_t>{}.swap(bindings);
    }
    return versions->Preserved(from, to);
  };
  std::optional<FlowReadVersions> copies;
  const auto same_saved_value = [&](FlowDefinitionId a, FlowDefinitionId b, bool actual = false) {
    if (a == b) return true;
    const auto& left = flow.definitions[a.value];
    const auto& right = flow.definitions[b.value];
    if (!left.original || !right.original) return false;
    const auto* x = std::get_if<OriginalSavedDefinition>(&left.original->origin);
    const auto* y = std::get_if<OriginalSavedDefinition>(&right.original->origin);
    if (x && y && saved_receiver_read(left) && saved_receiver_read(right)) return true;
    const bool saved = x && y;
    // Prefix saves already have a raw operand correspondence. Distinct
    // normal-result saves need the same projected value or a preserved
    // binding version after both result writes have been checked.
    if (saved) {
      const auto value = canonical(x->operand);
      if (!SameStageOperand(value, canonical(y->operand))) return false;
      if (!std::holds_alternative<analysis::ValueId>(value)) return true;
      const auto literal = input_literal(left);
      if (literal && literal == input_literal(right)) return true;
      const auto input = input_definition(left);
      if (input && input == input_definition(right)) {
        const auto& definition = flow.definitions[input->value];
        // A callback can update an exposed binding without an explicit write here.
        if (!flow.bindings[definition.binding.value].MayBeChangedByUserCode() &&
            !cyclic_points()[definition.point.value]) return true;
      }
    } else if (!normal_writes.empty() && normal_writes[a.value] && normal_writes[b.value] &&
        left.value == left.original->input && right.value == right.original->input) {
      // The projected operand of each checked result save can be the same
      // primitive without requiring either operand to read a live binding.
      const auto literal = input_literal(left);
      if (literal && literal == input_literal(right)) return true;
    }
    // Original stages sharing a native action can be enumerated in either
    // order. Reaching writes still need the expected stage to dominate them.
    const bool right_before = order.Dominates(right.point, left.point);
    const bool left_before = !actual && !right_before && order.Dominates(left.point, right.point);
    if (right_before || left_before) {
      const auto from = saved ? input_read(right_before ? right : left) : result_read(right_before ? b : a);
      const auto to = saved ? input_read(right_before ? left : right) : result_read(right_before ? a : b);
      if (from && to) {
        if ((saved || !flow.bindings[from->binding.value].MayBeChangedByUserCode()) &&
            preserved(*from, *to)) return true;
        if (saved) {
          // The slot may first capture a local copy and later capture the
          // same value directly. Resolve only unique, dominating copies and
          // prove the underlying reads still observe the same dynamic version.
          const auto start = visible_copy_root(*from), end = visible_copy_root(*to);
          if ((start != *from || end != *to) &&
              (preserved(start, end) || preserved(end, start))) return true;
          // A loop merge can have several reaching copies. Require a common
          // single-execution source for both saves, in addition to the raw
          // operand match and write ordering checked above.
          if (!copies) {
            std::vector<std::uint8_t> tracked(flow.bindings.size());
            for (std::size_t i = 0; i < tracked.size(); ++i)
              tracked[i] = !flow.bindings[i].MayBeChangedByUserCode();
            copies.emplace(flow, live, tracked, cyclic_points());
          }
          if (copies->Preserved(*from, *to)) return true;
        }
      }
    }
    return false;
  };
  // Distinct bytecode prefixes can become saves for one composed
  // expression. Transfer the count obligation only when every covered
  // throw sees the same later, equivalent private write in this statement.
  struct StageOwner {
    std::optional<FlowDefinitionId> shadow;
    std::optional<ExprId> replacement;
    bool fixed = false;
  };
  std::vector<StageOwner> owners;
  const auto observe = [&](FlowDefinitionId expected, std::optional<FlowDefinitionId> actual) {
    const auto from = flow.definitions[expected.value].point;
    const auto& stage = boundaries[from.value];
    if (!stage || stage->kind != BoundaryKind::kStage) return;
    const auto to = actual ? flow.definitions[actual->value].point : from;
    const auto& target = boundaries[to.value];
    if (owners.empty()) owners.resize(flow.expressions.size());
    auto& owner = owners[stage->root.value];
    if (owner.fixed) return;
    // A later private save can have no expression boundary of its own.
    // Record only a unique, equivalent reaching write that dominates the
    // entire expected expression. A second stage must independently observe
    // that very same write before we can propose a shared count.
    if (!target && actual && from != to && !owner.replacement &&
        (!owner.shadow || owner.shadow == actual) &&
        order.Dominates(from, to) && order.Dominates(to, flow.expressions[stage->root.value])) {
      const auto& write = flow.definitions[actual->value];
      const auto& slot = flow.bindings[write.binding.value];
      if (write.original && std::holds_alternative<OriginalSavedDefinition>(write.original->origin) &&
          write.binding == flow.definitions[expected.value].binding &&
          slot.exposure == FlowBindingExposure::kPrivate && !slot.MayBeChangedByUserCode()) {
        owner.shadow = actual;
        return;
      }
    }
    if (owner.shadow || from == to || !target || target->kind != BoundaryKind::kStage ||
        target->root == stage->root || !order.Dominates(from, to) ||
        !order.Dominates(to, flow.expressions[stage->root.value]) ||
        !flow.ExpressionOwner(stage->root) ||
        flow.ExpressionOwner(stage->root) != flow.ExpressionOwner(target->root) ||
        (owner.replacement && owner.replacement != target->root)) {
      owner.fixed = true;
      owner.replacement.reset();
    } else owner.replacement = target->root;
  };
  std::sort(expected_states.begin(), expected_states.end(), less);
  for (std::size_t i = 0; i < expected_states.size();) {
    const auto first = i;
    const auto expected = expected_states[i++];
    while (i < expected_states.size() && expected_states[i].query == expected.query) {
      need(same_saved_value(expected_states[i++].definition, expected.definition));
    }
    const auto range = reaching.At(expected.query);
    need(!range.empty());
    for (const auto& fact : range) {
      if (same_saved_value(fact.definition, expected.definition, true)) continue;
      // A proposed snapshot move can put another write before the throw.
      // Reject the entire move before it changes the committed projection.
      if (projection && !projection->transported_reads.empty())
        throw UnpairedExceptionStages{flow.events.size(), flow.ActiveEdgeCount()};
      need(false);
    }
    // Several bytecode exits may share the same native throw port.
    const bool unique = range.size() == 1 &&
        std::all_of(expected_states.begin() + first, expected_states.begin() + i,
            [&](const auto& row) { return row.definition == expected.definition; });
    for (auto j = first; j < i; ++j)
      observe(expected_states[j].definition, unique ? std::optional{range.front().definition} : std::nullopt);
  }
  // Each definition is anchored to its original normal entry or repeat edge.
  // The same physical Before may run after different such edges. Require a
  // current definition from that loop's verified set at every invocation.
  std::sort(step_expected.begin(), step_expected.end(), [&](const auto& a, const auto& b) {
    return a.query < b.query;
  });
  for (std::size_t i = 0; i < step_expected.size();) {
    const auto expected = step_expected[i++];
    while (i < step_expected.size() && step_expected[i].query == expected.query) {
      const auto& next = step_expected[i++];
      need(next.slot == expected.slot && next.entry_save == expected.entry_save);
    }
    const auto range = reaching.At(expected.query);
    need(!range.empty());
    for (const auto& fact : range) {
      // An ordinary throwing action can save the same invariant slot along
      // the loop body. Verify that this write captured the same runtime value
      // as the entry save. A carried slot still requires its own edge refresh.
      need(step_writes[fact.definition.value] == expected.slot ||
          (expected.entry_save && same_saved_value(fact.definition, *expected.entry_save, true)));
    }
  }
  // A native pattern cannot interrupt its iterator steps for standalone
  // saves. Offer an elision only when a strictly earlier write dominates this
  // save and the existing snapshot proof identifies the same runtime value.
  // The ordinary throw-port checks above still verify the original writes.
  std::size_t repeated = 0;
  for (const auto expression : pattern_saves) {
    const auto id = *definitions[expression.value];
    const auto& definition = flow.definitions[id.value];
    if (queried[definition.binding.value] == QueryAvailability::kUnavailable) continue;
    const auto range = reaching.At({definition.point, definition.binding});
    if (range.size() != 1) continue;
    const auto previous = range.front().definition;
    const auto earlier = flow.definitions[previous.value].point;
    if (earlier == definition.point || !order.Dominates(earlier, definition.point) ||
        !same_saved_value(id, previous, true)) continue;
    pattern_saves[repeated++] = expression;
  }
  if (repeated) {
    pattern_saves.resize(repeated);
    flow.repeated_pattern_saves = std::move(pattern_saves);
  }
  // If the original save has already been proved shadowed at every
  // covered throw, it may share the count of an intervening equivalent
  // save. Follow straight-line normal execution for the proposal only.
  // ExceptionStageCountsMatch still proves pairing in both directions
  // after refinement, including throws, bypasses and infinite paths.
  std::vector<std::uint8_t> visited;
  const auto paired = [&](FlowPoint point, ExprId fallback, std::optional<FlowDefinitionId> shadow = {}) {
    if (visited.empty()) visited.resize(flow.events.size());
    auto at = point;
    do {
      if (visited[at.value]) return fallback;
      visited[at.value] = 1;
      std::optional<FlowPoint> successor;
      for (auto edge = flow.events[at.value].outgoing; edge; edge = flow.edges[*edge].outgoing) {
        const auto& transfer = flow.edges[*edge];
        if (transfer.completion == FlowCompletion::kThrow) continue;
        if (transfer.completion != FlowCompletion::kNormal || successor) return fallback;
        successor = transfer.to;
      }
      if (!successor) return fallback;
      at = *successor;
    } while (!boundaries[at.value]);
    const auto& target = *boundaries[at.value];
    if (target.kind != BoundaryKind::kStage) return fallback;
    const auto& owner = owners[target.root.value];
    if (shadow ? (owner.fixed || owner.replacement || owner.shadow != shadow) : !owner.fixed) return fallback;
    const auto from = flow.events[point.value].definition;
    const auto to = flow.events[at.value].definition;
    if (!from || !to) return fallback;
    const auto slot = flow.definitions[from->value].binding;
    if (slot != flow.definitions[to->value].binding ||
        flow.bindings[slot.value].exposure != FlowBindingExposure::kPrivate ||
        !same_saved_value(*from, *to)) return fallback;
    return target.root;
  };
  // Count the outer prefix with the immediately following inner prefix
  // only when both are superseded in the same statement. Preserve every
  // write and check the proposed counts after completion refinement.
  for (std::size_t i = 0; !owners.empty() && i < query_count; ++i) {
    const auto point = queries[i];
    const auto& boundary = *boundaries[point.value];
    auto& owner = owners[boundary.root.value];
    if (boundary.kind != BoundaryKind::kStage || !owner.shadow || owner.fixed || owner.replacement) continue;
    const auto root = paired(point, boundary.root, owner.shadow);
    if (root == boundary.root || !flow.ExpressionOwner(root) ||
        flow.ExpressionOwner(root) != flow.ExpressionOwner(boundary.root)) continue;
    owner.replacement = root;
    owners[root.value].fixed = true;
  }
  // Without a paired prefix this remains a fixed owner, just like any
  // other write that has no boundary of its own.
  for (auto& owner : owners) if (owner.shadow && !owner.replacement) owner.fixed = true;
  visited.clear();
  std::vector<FlowStageBoundary> result; result.reserve(query_count);
  for (std::size_t i = 0; i < query_count; ++i) {
    const auto point = queries[i]; const auto boundary = *boundaries[point.value];
    auto root = boundary.root;
    if (!owners.empty()) {
      if (const auto other = owners[root.value].replacement; other && owners[other->value].fixed) {
        // Keep every physical save. The bidirectional execution verifier
        // still rejects any bypass, throw, repetition or intervening boundary.
        if (boundary.kind == BoundaryKind::kExpression) continue;
        root = paired(point, *other);
      }
    }
    result.push_back({point, root, boundary.kind});
  }
  return result;
}
bool ExceptionStageCountsMatch(const RecoveryFlow& flow) {
  std::vector<ResultStageBoundary> results;
  results.resize(flow.result_stage_boundaries.size());
  for (std::size_t i = 0; i < results.size(); ++i) {
    results[i] = flow.result_stage_boundaries[i];
  }
  const bool results_match = ResultStageCountsMatch(flow, results);
  if (flow.stage_boundaries.empty()) return results_match;
  const auto need = [](bool ok) { RequireTree(ok, TreeStructureError::kOwnership); };
  using BoundaryKind = FlowStageBoundaryKind;
  std::vector<std::optional<FlowStageBoundary>> boundaries;
  std::vector<FlowPoint> queries;
  boundaries.resize(flow.events.size()); queries.resize(flow.stage_boundaries.size());
  std::size_t query_count = 0;
  for (const auto boundary : flow.stage_boundaries) {
    need(boundary.point.value < boundaries.size() && !boundaries[boundary.point.value]);
    boundaries[boundary.point.value] = boundary; queries[query_count++] = boundary.point;
  }
  // Static dominance alone would permit one stage outside a repeated loop.
  // Pair universal boundary histories in BOTH directions, through every normal
  // and exceptional completion, so each stage executes once per expression.
  const auto counted = AnalyzeFlowBoundaryMotion(flow,
      std::span<const FlowPoint>(queries).first(query_count));
  if (const auto* error = std::get_if<TreeStructureError>(&counted)) throw *error;
  const auto& motion = std::get<FlowMotion>(counted);
  for (std::size_t i = 0; i < query_count; ++i) {
    const auto point = queries[i];
    // Correspondence still covers the original bytecode. Pair only the
    // execution boundaries that survive completion refinement.
    if (!motion.reachable[point.value]) continue;
    const auto here = *boundaries[point.value];
    if (here.kind == BoundaryKind::kStage) {
      const auto next = motion.next[point.value];
      if (!next || !boundaries[next->value] || boundaries[next->value]->root != here.root ||
          motion.previous[next->value] != point) return false;
    } else {
      const auto previous = motion.previous[point.value];
      if (!previous || !boundaries[previous->value] || boundaries[previous->value]->root != here.root ||
          boundaries[previous->value]->kind != BoundaryKind::kStage) return false;
    }
  }
  return results_match;
}
}  // namespace abcd::source
