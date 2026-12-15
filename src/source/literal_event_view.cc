// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "literal_event_view.h"
#include "derived_native_protocol.h"
#include "evaluation_plan.h"
#include <algorithm>

namespace abcd::source {
namespace {
using namespace analysis;
void Require(bool condition, LiteralEventError error) {
  if (!condition) throw error;
}
// One parent edge per original operand/definition. Memoized root resolution
// rejects cycles without rescanning a nested initializer for each ancestor.
LiteralEventView Derive(const ValueProgram& graph, const LiteralPlan& plan,
    const EvaluationPlan* evaluation = nullptr) {
  Require(plan.revision == graph.revision &&
      plan.cfg_revision == graph.cfg_revision, LiteralEventError::kRevision);
  LiteralEventView result{graph.revision, graph.cfg_revision, {}};
  std::vector<std::optional<OpId>> parents, roots;
  std::vector<std::optional<LiteralEventRole>> roles;
  std::vector<std::uint8_t> state;
  std::vector<OpId> stack;
  result.events.resize(graph.ops.size());
  parents.resize(graph.ops.size());
  roots.resize(graph.ops.size());
  roles.resize(graph.ops.size());
  state.resize(graph.ops.size());
  stack.resize(graph.ops.size());
  const auto valid = [&](OpId id) {
    Require(id.value < graph.ops.size() &&
        graph.ops[id.value].life == ValueLife::kLive,
        LiteralEventError::kCoverage);
  };
  for (const auto& object : plan.objects) {
    if (object.form != LiteralForm::kExpression && !ArrayOwnsStagedObject(plan, object)) continue;
    valid(object.allocation);
    Require(!roles[object.allocation.value], LiteralEventError::kOwnership);
    roles[object.allocation.value] = LiteralEventRole::kAllocation;
    Require(object.first <= plan.definitions.size() &&
        object.count <= plan.definitions.size() - object.first,
        LiteralEventError::kCoverage);
    for (std::size_t i = 0; i < object.count; ++i) {
      const auto definition = plan.definitions[object.first + i];
      valid(definition);
      Require(!roles[definition.value] && !parents[definition.value],
          LiteralEventError::kOwnership);
      roles[definition.value] = LiteralEventRole::kDefinition;
      parents[definition.value] = object.allocation;
    }
  }
  const auto* arrays = plan.arrays ? &*plan.arrays : nullptr;
  if (arrays) {
    Require(arrays->revision == graph.revision && arrays->cfg_revision == graph.cfg_revision,
        LiteralEventError::kRevision);
    for (const auto& array : arrays->arrays) {
      valid(array.allocation);
      Require(!roles[array.allocation.value], LiteralEventError::kOwnership);
      roles[array.allocation.value] = LiteralEventRole::kAllocation;
      Require(array.first <= arrays->steps.size() && array.count <= arrays->steps.size() - array.first,
          LiteralEventError::kCoverage);
      for (std::size_t i = 0; i < array.count; ++i) {
        const auto step = arrays->steps[array.first + i].operation;
        valid(step);
        Require(!roles[step.value] && !parents[step.value], LiteralEventError::kOwnership);
        roles[step.value] = LiteralEventRole::kArrayStep;
        parents[step.value] = array.allocation;
      }
    }
    Require(arrays->guards.empty() || arrays->guards.size() == graph.ops.size(), LiteralEventError::kCoverage);
    for (std::size_t i = 0; i < arrays->guards.size(); ++i) {
      if (const auto guard = arrays->guards[i]) {
        valid(*guard);
        Require(!roles[guard->value] && !parents[guard->value], LiteralEventError::kOwnership);
        roles[guard->value] = LiteralEventRole::kGuard;
        parents[guard->value] = OpId{static_cast<std::uint32_t>(i)};
      }
    }
  }
  const auto array_nested = arrays ? std::span(arrays->nested) : std::span<const std::optional<UseId>>{};
  Require((plan.nested.empty() || plan.nested.size() == graph.ops.size()) &&
      (array_nested.empty() || array_nested.size() == graph.ops.size()), LiteralEventError::kCoverage);
  for (std::size_t i = 0; i < std::max(plan.nested.size(), array_nested.size()); ++i) {
    const auto field_use = plan.nested.empty() ? std::nullopt : plan.nested[i];
    const auto array_use = array_nested.empty() ? std::nullopt : array_nested[i];
    // An enclosing array can replay a field operand with the same original
    // occurrence. A different occurrence, even under the same op, conflicts.
    Require(!field_use || !array_use || field_use == array_use, LiteralEventError::kOwnership);
    const auto use = field_use ? field_use : array_use;
    if (!use) continue;
    valid(OpId{static_cast<std::uint32_t>(i)});
    Require(use->value < graph.uses.size() && graph.uses[use->value].life == ValueLife::kLive,
        LiteralEventError::kCoverage);
    const auto* owner = std::get_if<OpId>(&graph.uses[use->value].owner);
    Require(owner && !parents[i], LiteralEventError::kOwnership);
    valid(*owner);
    parents[i] = *owner;
    if (!roles[i]) roles[i] = LiteralEventRole::kOperand;
  }
  enum class GuardInput { kValue, kReceiver };
  const auto attach_guard = [&](OpId read, OpId guard, GuardInput kind = GuardInput::kValue) {
    Require(read.value < roles.size(), LiteralEventError::kCorrespondence);
    if (!roles[read.value]) return;
    valid(read); valid(guard);
    Require(kind == GuardInput::kReceiver
                ? evaluation && evaluation->operations[guard.value].kind == EvaluationKind::kReceiverGuard
                : std::holds_alternative<ValueGuard>(graph.ops[guard.value].operation),
            LiteralEventError::kCorrespondence);
    if (roles[guard.value]) {
      Require(roles[guard.value] == LiteralEventRole::kGuard && parents[guard.value] == read,
              LiteralEventError::kOwnership);
      return;
    }
    roles[guard.value] = LiteralEventRole::kGuard;
    parents[guard.value] = read;
  };
  if (evaluation) {
    Require((!evaluation->cells && evaluation->receiver_guards.empty()) ||
        evaluation->operations.size() == graph.ops.size(),
        LiteralEventError::kCorrespondence);
    // Captured this can reach its check through SSA copies. Keep the
    // original throw port in the same arm as the verified lexical read.
    for (const auto guard : evaluation->receiver_guards) {
      valid(guard);
      const auto input = InitializedReceiverCheckInput(graph, guard);
      if (!input) continue;
      if (const auto load = CapturedReceiverLoad(graph, ResolveEvaluationValue(*evaluation, *input)))
        attach_guard(*load, guard, GuardInput::kReceiver);
    }
    for (const auto& module : evaluation->modules) {
      if (module.pair.guard) attach_guard(module.pair.read, *module.pair.guard);
    }
    for (const auto& read : evaluation->guarded_reads) attach_guard(read.read, read.guard);
  }
  const auto member_owners = evaluation ? std::span(evaluation->member_owners) :
      std::span<const std::optional<OpId>>{};
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (state[i]) continue;
    std::size_t depth = 0, at = i;
    while (!state[at]) {
      const OpId id{static_cast<std::uint32_t>(at)};
      // A projected member is part of its allocation's original effect
      // interval. Resolve it in the same parent walk as ordinary fields.
      if (!member_owners.empty() && member_owners[at] &&
          evaluation->operations[at].kind == EvaluationKind::kMemberProjection) {
        const auto owner = *member_owners[at];
        if (roles[owner.value] == LiteralEventRole::kAllocation) {
          valid(id);
          Require(!parents[at] || parents[at] == owner, LiteralEventError::kOwnership);
          if (!roles[at]) roles[at] = LiteralEventRole::kMemberInstallation;
          parents[at] = owner;
        }
      }
      // An initialized lexical guard belongs to the same literal as its
      // proved read. Keep its original phase and catch event in the census.
      if (evaluation && evaluation->cells && evaluation->operations[at].kind == EvaluationKind::kCellGuard) {
        if (const auto input = InitializedCellGuardInput(graph, *evaluation->cells, id)) {
          const auto& read = std::get<OpResult>(graph.values[input->value].origin);
          attach_guard(read.op, id);
        }
      }
      state[at] = 1;
      stack[depth++] = id;
      if (!parents[at]) {
        if (roles[at] == LiteralEventRole::kAllocation)
          roots[at] = OpId{static_cast<std::uint32_t>(at)};
        break;
      }
      at = parents[at]->value;
    }
    Require(!parents[at] || state[at] == 2, LiteralEventError::kOwnership);
    const auto root = roots[at];
    while (depth) {
      const auto id = stack[--depth];
      roots[id.value] = root;
      state[id.value] = 2;
    }
  }
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (!roots[i]) continue;
    Require(roles[i].has_value(), LiteralEventError::kOwnership);
    const auto& op = graph.ops[i];
    std::optional<WorkBlockId> commit;
    if (op.result) {
      Require(op.result->value < graph.values.size(), LiteralEventError::kCoverage);
      const auto* origin = std::get_if<OpResult>(&graph.values[op.result->value].origin);
      Require(origin && origin->op.value == i, LiteralEventError::kCorrespondence);
      commit = origin->commit;
    }
    const auto array_use = arrays && !arrays->nested.empty() ? arrays->nested[i] : std::nullopt;
    const auto literal_use = plan.nested.empty() ? std::nullopt : plan.nested[i];
    result.events[i] = LiteralEvent{OpId{static_cast<std::uint32_t>(i)},
        *roots[i], *roles[i], array_use ? array_use : literal_use, commit, {}};
  }
  // Definitions often have no SSA result; their Commit is a phase identity,
  // not an invented result value. Retain it independently of OpResult.
  for (std::size_t b = 0; b < graph.phases.size(); ++b) {
    const auto& phase = graph.phases[b];
    if (phase.phase != ExceptionPhase::kCommit || !phase.operation) continue;
    Require(phase.operation->value < result.events.size(), LiteralEventError::kCoverage);
    auto& event = result.events[phase.operation->value];
    if (!event) continue;
    const WorkBlockId commit{static_cast<std::uint32_t>(b)};
    Require(!event->commit || event->commit == commit, LiteralEventError::kCorrespondence);
    event->commit = commit;
  }
  for (std::size_t i = 0; i < graph.exceptional_exits.size(); ++i) {
    const auto& exit = graph.exceptional_exits[i];
    Require(exit.op.value < graph.ops.size(), LiteralEventError::kCoverage);
    auto& event = result.events[exit.op.value];
    if (!event) continue;
    Require(!event->exception_exit && graph.ops[exit.op.value].exceptional ==
        ExceptionalCompletion::kMayThrow, LiteralEventError::kCorrespondence);
    event->exception_exit = i;
  }
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (!result.events[i]) continue;
    Require(result.events[i]->exception_exit.has_value() ==
        (graph.ops[i].exceptional == ExceptionalCompletion::kMayThrow),
        LiteralEventError::kCorrespondence);
  }
  return result;
}
}  // namespace
LiteralEventView BuildLiteralEventView(const analysis::ValueProgram& graph,
    const LiteralPlan& plan) {
  return Derive(graph, plan);
}
LiteralEventView BuildLiteralEventView(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan) {
  Require(plan.literals.has_value(), LiteralEventError::kCoverage);
  return Derive(graph, *plan.literals, &plan);
}
void VerifyLiteralEventView(const analysis::ValueProgram& graph,
    const LiteralPlan& plan, const LiteralEventView& view) {
  Require(view.revision == graph.revision && view.cfg_revision == graph.cfg_revision,
      LiteralEventError::kRevision);
  const auto expected = Derive(graph, plan);
  Require(view.events.size() == expected.events.size(), LiteralEventError::kCoverage);
  for (std::size_t i = 0; i < expected.events.size(); ++i) {
    Require(view.events[i] == expected.events[i], LiteralEventError::kCorrespondence);
  }
}
}  // namespace abcd::source
