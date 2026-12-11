// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "numeric_update.h"
#include "effect_order.h"
#include "evaluation_plan.h"
#include "tree_checks.h"
namespace abcd::source {
namespace {
using namespace analysis;
std::optional<OpId> Conversion(const ValueProgram& graph, const EvaluationPlan& plan, OpId update) {
  const auto& op = graph.ops[update.value];
  const auto* unary = std::get_if<ValueUnary>(&op.operation);
  if (op.life != ValueLife::kLive || !unary || !op.result || op.use_count != 1 ||
      (unary->op != UnaryOperator::kIncrement && unary->op != UnaryOperator::kDecrement)) return {};
  const auto operand = ResolveEvaluationOperand(plan, graph.uses[op.first_use.value].operand);
  const auto* value = std::get_if<ValueId>(&operand);
  const auto* result = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
  if (!result) return {};
  const auto& source = graph.ops[result->op.value];
  const auto* conversion = std::get_if<ValueUnary>(&source.operation);
  if (source.life != ValueLife::kLive || !source.result || source.use_count != 1 || !conversion ||
      conversion->op != UnaryOperator::kToNumeric) return {};
  return result->op;
}
EffectOrder Order(const ValueProgram& graph, const EvaluationPlan& plan, TreeCheckBudget& budget) {
  std::vector<ExecutionAnchor> anchors;
  budget.Array(anchors, graph.ops.size());
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    budget.Step();
    if (const auto source = Conversion(graph, plan, {static_cast<std::uint32_t>(i)})) {
      anchors[i] = ExecutionAnchor::kRequired;
      anchors[source->value] = ExecutionAnchor::kRequired;
    }
  }
  auto result = BuildEffectOrder(graph, budget.Remaining(), {}, anchors);
  if (const auto* error = std::get_if<ValueAvailabilityError>(&result)) {
    if (*error == ValueAvailabilityError::kResourceLimit) throw TreeStructureError::kResourceLimit;
    if (*error == ValueAvailabilityError::kWorkLimit) throw TreeStructureError::kWorkLimit;
    throw EvaluationError::kOwnership;
  }
  auto order = std::get<EffectOrder>(std::move(result));
  budget.Admit(order.allocated_bytes, 1); budget.Step(order.work);
  return order;
}
bool Paired(const ValueProgram& graph, const EffectOrder& order, OpId source, OpId update) {
  const auto& op = graph.ops[update.value];
  // The common effect equations admit copies and pure control splitting, but
  // not an intervening callback, bypass or extra dynamic execution. Keep both
  // throw/commit ports; this relation never declares the update nonthrowing.
  return order->after[source.value] == update &&
      order->before[update.value] == EffectPredecessor{source} &&
      order.Before(graph, source, op.block, op.order);
}
}
void BuildNumericUpdates(const analysis::ValueProgram& graph, EvaluationPlan& plan, TreeCheckBudget& budget) {
  bool needed = false;
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    budget.Step(); needed |= Conversion(graph, plan, {static_cast<std::uint32_t>(i)}).has_value();
  }
  if (!needed) return;
  const auto before_order = budget.ActiveBytes();
  std::size_t order_bytes;
  {
    const auto order = Order(graph, plan, budget);
    order_bytes = budget.ActiveBytes() - before_order;
    budget.Array(plan.numeric_updates, graph.ops.size());
    budget.Array(plan.numeric_successors, graph.ops.size());
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      budget.Step(); const analysis::OpId update{static_cast<std::uint32_t>(i)};
      const auto source = Conversion(graph, plan, update);
      if (source && Paired(graph, order, *source, update)) {
        // A successful must-reach successor is unique. Both queries must use
        // this same alias-resolved identity, never a raw one-hop use chain.
        if (plan.numeric_successors[source->value]) throw EvaluationError::kOwnership;
        plan.numeric_updates[i] = source;
        plan.numeric_successors[source->value] = update;
      }
    }
  }
  // Only the numeric pair columns survive. A shared order is charged by its
  // cache owner. The queries here still admit the full proof peak and work.
  budget.Release(order_bytes);
}
void VerifyNumericUpdates(const analysis::ValueProgram& graph, const EvaluationPlan& plan, TreeCheckBudget& budget) {
  if (plan.numeric_updates.empty() && plan.numeric_successors.empty()) return;
  if (plan.numeric_updates.size() != graph.ops.size() ||
      plan.numeric_successors.size() != graph.ops.size()) throw EvaluationError::kOwnership;
  const auto order = Order(graph, plan, budget);
  for (std::size_t i = 0; i < plan.numeric_updates.size(); ++i) {
    budget.Step();
    if (const auto update = plan.numeric_successors[i]; update &&
        (update->value >= graph.ops.size() ||
         plan.numeric_updates[update->value] != analysis::OpId{static_cast<std::uint32_t>(i)}))
      throw EvaluationError::kOwnership;
    if (!plan.numeric_updates[i]) continue;
    const analysis::OpId update{static_cast<std::uint32_t>(i)};
    const auto source = Conversion(graph, plan, update);
    if (source != plan.numeric_updates[i] || plan.numeric_successors[source->value] != update ||
        !Paired(graph, order, *source, update))
      throw EvaluationError::kOwnership;
  }
}
}
