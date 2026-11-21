#include "assignment_values.h"
#include "evaluation_aliases.h"
namespace abcd::source {
namespace {
using namespace analysis;
void Require(bool ok) { if (!ok) throw EvaluationError::kOwnership; }
// Exactly one write and one consumer may share this occurrence. Additional
// observations require separate materialization, never duplicated evaluation.
constexpr std::uint32_t kStoreAndConsumerUses = 2;
constexpr std::uint32_t kExtraObservation = kStoreAndConsumerUses + 1;
struct Observations { std::uint32_t count = 0; std::optional<UseId> store, consumer; };
std::vector<Observations> Census(const ValueProgram& graph, const EvaluationPlan& plan, TreeCheckBudget& budget) {
  std::vector<Observations> counts; budget.Array(counts, graph.values.size());
  for (std::size_t u = 0; u < graph.uses.size(); ++u) {
    budget.Step(); const auto& use = graph.uses[u];
    if (use.life != ValueLife::kLive || IsIdentityPhiInput(plan, use)) continue;
    const auto* owner = std::get_if<OpId>(&use.owner);
    if (owner && (graph.ops[owner->value].life != ValueLife::kLive ||
        plan.operations[owner->value].kind == EvaluationKind::kAlias ||
        plan.operations[owner->value].kind == EvaluationKind::kElidedPure)) continue;
    const auto operand = ResolveEvaluationOperand(plan, use.operand);
    const auto* value = std::get_if<ValueId>(&operand);
    if (!value || !graph.values[value->value].domain.IsLanguage()) continue;
    auto& item = counts[value->value]; if (item.count < kExtraObservation) ++item.count;
    if (!owner) {
      if (use.role == OperandRole::kPhiInput && use.incoming && std::holds_alternative<EdgeId>(*use.incoming))
        item.consumer = UseId{static_cast<std::uint32_t>(u)};
      continue;
    }
    const auto& op = graph.ops[owner->value]; const auto shape = DescribeEvaluation(op.operation);
    bool declaration = false;
    if (std::holds_alternative<ValueLexicalStore>(op.operation)) {
      const auto cell = plan.cells && owner->value < plan.cells->cells.operations.size()
          ? plan.cells->cells.operations[owner->value] : std::nullopt;
      declaration = !cell || (cell->value < plan.cells->deferred.size() &&
          plan.cells->deferred[cell->value] == *owner);
    }
    const bool stored = !declaration && shape && shape->assignment_result == use.role && !op.result &&
        use.purpose == ReadPurpose::kOperand;
    if (stored) item.store = UseId{static_cast<std::uint32_t>(u)};
    else if (shape && use.purpose == ReadPurpose::kOperand && u >= op.first_use.value &&
        u - op.first_use.value < op.use_count &&
        !CheckEvaluationUse(graph, use, *shape, static_cast<std::uint32_t>(u - op.first_use.value)))
      // A stored value may feed any ordinary expression operand. Candidate
      // identity is independent of its composition (e.g. arithmetic, a key or
      // a call argument); fresh scheduling still proves write-before-consumer.
      item.consumer = UseId{static_cast<std::uint32_t>(u)};
  }
  return counts;
}
}
std::optional<analysis::OpId> AssignmentProducer(const EvaluationPlan& plan, analysis::UseId use) {
  if(use.value<MemberUpdates(plan).results.size() && MemberUpdates(plan).results[use.value])return MemberUpdates(plan).results[use.value];
  return use.value < plan.assignment_values.size() ? plan.assignment_values[use.value] : std::nullopt;
}
std::optional<analysis::OpId> EvaluationProducer(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::UseId use) {
  if (const auto assignment = AssignmentProducer(plan, use)) return assignment;
  const auto operand = ResolveEvaluationOperand(plan, graph.uses[use.value].operand);
  if (plan.literals && RepeatedLiteralOperand(graph, &*plan.literals, operand)) return {};
  const auto* value = std::get_if<analysis::ValueId>(&operand);
  const auto* result = value ? std::get_if<analysis::OpResult>(&graph.values[value->value].origin) : nullptr;
  return result ? std::optional{result->op} : std::nullopt;
}
void BuildAssignmentValues(const ValueProgram& graph, EvaluationPlan& plan, TreeCheckBudget& budget) {
  bool needed = false;
  for (const auto& op : graph.ops) {
    budget.Step(); const auto shape = DescribeEvaluation(op.operation);
    needed |= op.life == ValueLife::kLive && shape && shape->assignment_result.has_value();
  }
  if (!needed) return;
  const auto counts = Census(graph, plan, budget);
  for (const auto& item : counts) {
    budget.Step(); if (item.count != kStoreAndConsumerUses || !item.store || !item.consumer) continue;
    const auto store = std::get<OpId>(graph.uses[item.store->value].owner);
    if (plan.assignment_values.empty()) {
      budget.Array(plan.assignment_values, graph.uses.size());
      budget.Array(plan.assignment_consumers, graph.ops.size());
    }
    plan.assignment_values[item.consumer->value] = store;
    plan.assignment_consumers[store.value] = item.consumer;
  }
}
void VerifyAssignmentValues(const ValueProgram& graph, const EvaluationPlan& plan, TreeCheckBudget& budget) {
  if (plan.assignment_values.empty()) { Require(plan.assignment_consumers.empty()); return; }
  Require(plan.assignment_values.size() == graph.uses.size() && plan.assignment_consumers.size() == graph.ops.size());
  const auto counts = Census(graph, plan, budget);
  std::vector<std::uint8_t> seen; budget.Array(seen, graph.ops.size());
  for (std::size_t u = 0; u < plan.assignment_values.size(); ++u) {
    budget.Step(); if (!plan.assignment_values[u]) continue;
    const auto store = *plan.assignment_values[u]; Require(store.value < graph.ops.size() && !seen[store.value]++);
    const auto input = ResolveEvaluationOperand(plan, graph.uses[u].operand);
    const auto* value = std::get_if<ValueId>(&input); Require(value && value->value < counts.size());
    const auto& item = counts[value->value];
    Require(item.count == kStoreAndConsumerUses && item.store && item.consumer == UseId{static_cast<std::uint32_t>(u)} &&
        graph.uses[item.store->value].owner == decltype(OperandUse::owner){store});
    const auto& placement = plan.operations[store.value];
    const bool phi = std::holds_alternative<ValueId>(graph.uses[u].owner);
    Require(plan.assignment_consumers[store.value] == item.consumer &&
        placement.kind == (phi ? EvaluationKind::kPhiInput : EvaluationKind::kInline) &&
        placement.consumer == item.consumer && !placement.temporary);
    // The common schedule verifier must independently prove execution, effect
    // suffix, key/RHS boundary and (for phased IR) successful Commit/catch state.
  }
  for (std::size_t i = 0; i < seen.size(); ++i) {
    budget.Step(); Require(bool(seen[i]) == plan.assignment_consumers[i].has_value());
  }
}
}  // namespace abcd::source
