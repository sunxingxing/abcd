// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "assignment_values.h"
#include "../analysis/value_edits.h"
#include "effect_order.h"
#include "evaluation_aliases.h"
#include "evaluation_liveness.h"
#include "evaluation_sequence.h"
#include "module_evaluation.h"
#include "phase_corridor.h"
namespace abcd::source {
namespace {
using namespace analysis;
void Require(bool ok) { if (!ok) throw EvaluationError::kOwnership; }
// An effectful RHS belongs to one store and one consumer. A materialized
// invocation input can also have independent reads of the same SSA value.
constexpr std::uint8_t kStoreAndConsumerUses = 2;
constexpr std::uint8_t kExtraObservation = kStoreAndConsumerUses + 1;
enum class ObservationKind : std::uint8_t { kOther, kStore, kConsumer };
struct Observation { ValueId value; ObservationKind kind; bool phi_copy = false; };
struct Observations {
  std::uint8_t count = 0;
  bool competing_store = false;
  bool retained_input = false;
  bool competing_consumer = false;
  std::optional<UseId> store, consumer;
  bool Proposed() const { return store && consumer && (count == kStoreAndConsumerUses ||
      (retained_input && !competing_consumer)); }
};
bool InvocationInput(const ValueProgram& graph, const EvaluationPlan& plan, ValueId value) {
  return std::holds_alternative<EntryDefinition>(graph.values[value.value].origin) &&
      RetainedEvaluationLifetime(graph, plan, value) == EvaluationStorageLifetime::kInvocation;
}
bool SameAssignmentProtection(const ValueProgram& graph, OpId store, const OperandUse& use) {
  const auto* layout = ScopedExceptionLayout::Find(graph);
  if (!layout) return true;
  const auto consumer = [&]() -> std::optional<WorkBlockId> {
    if (const auto* op = std::get_if<OpId>(&use.owner)) {
      if (op->value >= graph.ops.size()) return {};
      return graph.ops[op->value].block;
    }
    const auto* edge = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
    if (!edge || edge->value >= graph.edges.size()) return {};
    return graph.edges[edge->value].source;
  }();
  const auto producer = graph.ops[store.value].block;
  if (!consumer || producer.value >= graph.phases.size() || consumer->value >= graph.phases.size()) return false;
  const auto from = graph.phases[producer.value].instruction.value;
  const auto to = graph.phases[consumer->value].instruction.value;
  // Assignment-result ownership includes the write itself. A use in another
  // protected scope still observes the original RHS, but cannot host the write.
  return from < layout->scopes.size() && to < layout->scopes.size() &&
      layout->scopes[from] == layout->scopes[to];
}
bool AssignmentAvailable(const ValueProgram& graph, OpId store, UseId consumer,
                         std::optional<EffectOrder>& order) {
  const auto& op = graph.ops[store.value];
  const auto& use = graph.uses[consumer.value];
  WorkBlockId block;
  std::uint32_t position;
  if (const auto* owner = std::get_if<OpId>(&use.owner)) {
    block = graph.ops[owner->value].block;
    position = graph.ops[owner->value].order;
  } else {
    const auto incoming = std::get<EdgeId>(*use.incoming);
    if (incoming.value >= graph.edges.size()) throw EvaluationError::kInvalidGraph;
    const auto& edge = graph.edges[incoming.value];
    block = edge.source;
    if (block.value >= graph.blocks.size()) throw EvaluationError::kInvalidGraph;
    position = graph.blocks[block.value].op_count;
    if (block == op.block && edge.kind == FlowEdgeKind::kException) return false;
  }
  if (op.block == block) return op.order < position;
  // At most one original-flow index for all cross-block proposals.
  if (!order) {
    auto built = BuildEffectOrder(graph);
    if (const auto* error = std::get_if<ValueAvailabilityError>(&built)) {
      if (*error == ValueAvailabilityError::kResourceLimit) throw EvaluationError::kResourceLimit;
      if (*error == ValueAvailabilityError::kWorkLimit) throw EvaluationError::kWorkLimit;
      throw EvaluationError::kUnavailableValue;
    }
    order.emplace(std::get<EffectOrder>(std::move(built)));
  }
  return order->Before(graph, store, block, position);
}
std::vector<Observations> Census(const ValueProgram& graph, const EvaluationPlan& plan,
    std::span<const std::optional<OpId>> module_peers, std::optional<EffectOrder>& order) {
  std::vector<Observations> counts; counts.resize(graph.values.size());
  {
    std::vector<std::optional<OpId>> destinations;
    if (plan.literals) for (const auto& object : plan.literals->objects) {
      if (object.form != LiteralForm::kExpression) continue;
      if (destinations.empty()) destinations.resize(graph.ops.size());
      for (const auto id : std::span(plan.literals->definitions).subspan(object.first, object.count)) {
        destinations[id.value] = object.allocation;
      }
    }
    const auto* arrays = ArrayInitializations(plan);
    // Consecutive operands of the same operation have the same shape.
    std::optional<OpId> last_owner;
    std::optional<EvaluationShape> shape;
    const auto observe = [&](std::size_t u) -> std::optional<Observation> {
      const auto& use = graph.uses[u];
      if (use.life != ValueLife::kLive || IsIdentityPhiInput(plan, use)) return {};
      const auto* owner = std::get_if<OpId>(&use.owner);
      if (owner && (graph.ops[owner->value].life != ValueLife::kLive ||
          plan.operations[owner->value].kind == EvaluationKind::kAlias ||
          plan.operations[owner->value].kind == EvaluationKind::kElidedPure)) return {};
      const auto operand = ResolveEvaluationOperand(plan, use.operand);
      const auto* value = std::get_if<ValueId>(&operand);
      if (!value || !graph.values[value->value].domain.IsLanguage()) return {};
      if (owner && use.role == OperandRole::kGuardValue) {
        const auto* origin = std::get_if<OpResult>(&graph.values[value->value].origin);
        if (origin && IsPairedModuleGuard(graph, module_peers, origin->op, *owner)) return {};
      }
      // An owned construction's destination is internal to its value. Count
      // RHS/key uses, staged writes, and observations of other allocations.
      if (owner && graph.ops[owner->value].first_use.value == u) {
        const auto* origin = std::get_if<OpResult>(&graph.values[value->value].origin);
        if (origin) {
          const bool object_base = use.role == OperandRole::kBase && !destinations.empty() &&
              destinations[owner->value] == origin->op;
          const bool array_base = (use.role == OperandRole::kBase || use.role == OperandRole::kDestination) &&
              arrays && owner->value < arrays->owners.size() && arrays->owners[owner->value] == origin->op;
          if (object_base || array_base) return {};
        }
      }
      if (!owner) return Observation{*value,
          use.role == OperandRole::kPhiInput && use.incoming && std::holds_alternative<EdgeId>(*use.incoming)
              ? ObservationKind::kConsumer : ObservationKind::kOther};
      const auto& op = graph.ops[owner->value];
      if (last_owner != *owner) {
        shape = DescribeEvaluation(op.operation);
        last_owner = *owner;
      }
      const bool declaration = std::holds_alternative<ValueLexicalStore>(op.operation) &&
          !IsLexicalAssignment(plan, *owner);
      const bool stored = !declaration && shape && shape->assignment_result == use.role && !op.result &&
          use.purpose == ReadPurpose::kOperand;
      const bool copy = plan.flow == EvaluationFlow::kPhased &&
          std::holds_alternative<PhiDefinition>(graph.values[value->value].origin) &&
          std::holds_alternative<ValueCopy>(op.operation) && CanErasePureOp(op) &&
          op.result && op.use_count == 1 && use.purpose == ReadPurpose::kOperand;
      if (stored) return Observation{*value, ObservationKind::kStore};
      const bool consumed = shape && use.purpose == ReadPurpose::kOperand && u >= op.first_use.value &&
          u - op.first_use.value < op.use_count &&
          !CheckEvaluationUse(graph, use, *shape, static_cast<std::uint32_t>(u - op.first_use.value));
      return Observation{*value, consumed ? ObservationKind::kConsumer : ObservationKind::kOther, copy};
    };
    bool copied_stores = false, shared_inputs = false;
    for (std::size_t u = 0; u < graph.uses.size(); ++u) {
      const auto observation = observe(u);
      if (!observation) continue;
      auto& item = counts[observation->value.value];
      if (item.count < kExtraObservation) ++item.count;
      const UseId use{static_cast<std::uint32_t>(u)};
      if (observation->kind == ObservationKind::kStore) {
        item.competing_store |= item.store.has_value(); item.store = use;
      } else if (observation->kind == ObservationKind::kConsumer && (!observation->phi_copy || !item.consumer)) {
        item.consumer = use;
      }
      if (observation->phi_copy && !item.store) item.store = use;
      copied_stores |= observation->phi_copy;
      if (!shared_inputs && item.count == kExtraObservation && item.store && item.consumer &&
          !item.competing_store && InvocationInput(graph, plan, observation->value)) shared_inputs = true;
    }
    if (copied_stores) for (auto& item : counts) {
      if (item.count != kStoreAndConsumerUses || !item.consumer || !item.store) continue;
      const auto& store = graph.ops[std::get<OpId>(graph.uses[item.store->value].owner).value];
      if (!std::holds_alternative<ValueCopy>(store.operation)) continue;
      // The copy remains the original read in the RHS. Relate the two
      // observations only when no other effective use of its value exists.
      const auto& copy = counts[ResolveEvaluationValue(plan, *store.result).value];
      item.store = item.consumer != item.store && copy.count == 1 ? copy.store : std::nullopt;
    }
    if (shared_inputs) for (std::uint32_t u = 0; u < graph.uses.size(); ++u) {
      const auto observation = observe(u);
      if (!observation || observation->kind != ObservationKind::kConsumer) continue;
      auto& item = counts[observation->value.value];
      if (!item.retained_input) {
        if (item.count != kExtraObservation || !item.store || item.competing_store ||
            !InvocationInput(graph, plan, observation->value)) continue;
        item.consumer.reset(); item.retained_input = true;
      }
      if (item.competing_consumer) continue;
      const auto store = std::get<OpId>(graph.uses[item.store->value].owner);
      // Other reads of an invocation snapshot do not evaluate its source
      // again. Only an observation reached after this store can own it.
      if (!AssignmentAvailable(graph, store, UseId{u}, order)) continue;
      if (item.consumer) item.competing_consumer = true;
      else item.consumer = UseId{u};
    }
  }
  return counts;
}
}
bool IsLexicalAssignment(const EvaluationPlan& plan, analysis::OpId operation) {
  if (!plan.cells || operation.value >= plan.cells->cells.operations.size()) return false;
  const auto cell = plan.cells->cells.operations[operation.value];
  const auto& deferred = plan.cells->deferred;
  return cell && (cell->value >= deferred.size() || deferred[cell->value] != operation);
}
std::optional<analysis::OpId> AssignmentProducer(const EvaluationPlan& plan, analysis::UseId use) {
  if (plan.member_updates) {
    const auto& results = plan.member_updates->results;
    if (use.value < results.size() && results[use.value]) return results[use.value];
  }
  return use.value < plan.assignment_values.size() ? plan.assignment_values[use.value] : std::nullopt;
}
std::optional<analysis::OpId> EvaluationProducer(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::UseId use) {
  if (const auto assignment = AssignmentProducer(plan, use)) return assignment;
  const auto operand = ResolveEvaluationOperand(plan, graph.uses[use.value].operand);
  if (RepeatedEvaluationOperand(graph, plan, operand)) return {};
  const auto* value = std::get_if<analysis::ValueId>(&operand);
  const auto* result = value ? std::get_if<analysis::OpResult>(&graph.values[value->value].origin) : nullptr;
  return result ? std::optional{result->op} : std::nullopt;
}
void BuildAssignmentValues(const ValueProgram& graph, EvaluationPlan& plan,
    std::span<const std::optional<OpId>> module_peers, const EvaluationSequence& sequence,
    std::span<const std::optional<UseId>> rejected) {
  // The caller's live-operation census has established an assignment
  // candidate. Availability and ownership still depend on this plan.
  std::optional<EffectOrder> order;
  const auto counts = Census(graph, plan, module_peers, order);
  for (std::uint32_t v = 0; v < counts.size(); ++v) {
    const auto& item = counts[v]; if (!item.Proposed()) continue;
    const auto store = std::get<OpId>(graph.uses[item.store->value].owner);
    if (!rejected.empty() && rejected[store.value] == item.consumer) continue;
    if (!SameAssignmentProtection(graph, store, graph.uses[item.consumer->value])) continue;
    const auto* consumer = std::get_if<OpId>(&graph.uses[item.consumer->value].owner);
    if (plan.flow == EvaluationFlow::kNormal && consumer && InvocationInput(graph, plan, {v})) {
      // A captured store can dominate a conditional read of its input. It
      // is eager only if the existing schedule puts both in one execution
      // corridor. Keep the original observation census for ambiguous uses.
      if (!sequence.Before(store, *consumer)) continue;
    } else if (!item.retained_input &&
        !AssignmentAvailable(graph, store, *item.consumer, order)) continue;
    if (plan.assignment_values.empty()) {
      plan.assignment_values.resize(graph.uses.size());
      plan.assignment_consumers.resize(graph.ops.size());
    }
    plan.assignment_values[item.consumer->value] = store;
    plan.assignment_consumers[store.value] = item.consumer;
  }
}
void VerifyAssignmentValues(const ValueProgram& graph, const EvaluationPlan& plan,
    std::span<const std::optional<OpId>> module_peers) {
  if (plan.assignment_values.empty()) { Require(plan.assignment_consumers.empty()); return; }
  Require(plan.assignment_values.size() == graph.uses.size() && plan.assignment_consumers.size() == graph.ops.size());
  std::optional<EffectOrder> order;
  const auto counts = Census(graph, plan, module_peers, order);
  std::vector<std::uint8_t> seen; seen.resize(graph.ops.size());
  for (std::size_t u = 0; u < plan.assignment_values.size(); ++u) {
    if (!plan.assignment_values[u]) continue;
    const auto store = *plan.assignment_values[u]; Require(store.value < graph.ops.size() && !seen[store.value]++);
    const auto input = ResolveEvaluationOperand(plan, graph.uses[u].operand);
    const auto* value = std::get_if<ValueId>(&input); Require(value && value->value < counts.size());
    const auto& item = counts[value->value];
    Require(item.Proposed() && item.consumer == UseId{static_cast<std::uint32_t>(u)} &&
        graph.uses[item.store->value].owner == decltype(OperandUse::owner){store} &&
        SameAssignmentProtection(graph, store, graph.uses[u]));
    const auto& placement = plan.operations[store.value];
    Require(plan.assignment_consumers[store.value] == item.consumer &&
        placement.kind == AssignmentResultKind(graph.uses[u]) &&
        placement.consumer == item.consumer && !placement.temporary);
    // The common schedule verifier must independently prove execution, effect
    // suffix, key/RHS boundary and (for phased IR) successful Commit/catch state.
  }
  for (std::size_t i = 0; i < seen.size(); ++i) {
    Require(bool(seen[i]) == plan.assignment_consumers[i].has_value());
  }
}
}  // namespace abcd::source
