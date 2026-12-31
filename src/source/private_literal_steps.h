// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_SOURCE_PRIVATE_LITERAL_STEPS_H_
#define ABCD_SOURCE_PRIVATE_LITERAL_STEPS_H_

#include "evaluation_plan.h"
#include "../analysis/value_edits.h"

namespace abcd::source {
inline bool IsNullPrototypeValue(const analysis::ValueProgram& graph, const analysis::ValueOperand& input) {
  using namespace analysis;
  if (input == ValueOperand{SpecialValue::kNull}) return true;
  // Phased register SSA can retain the original LDNULL as a scalar copy.
  // Use the checked definition, never a value guessed from a register number.
  const auto* id = std::get_if<ValueId>(&input);
  if (!id || id->value >= graph.values.size()) return false;
  const auto* origin = std::get_if<OpResult>(&graph.values[id->value].origin);
  if (!origin || origin->op.value >= graph.ops.size()) return false;
  const auto& op = graph.ops[origin->op.value];
  if (op.life != ValueLife::kLive || !std::holds_alternative<ValueCopy>(op.operation) ||
      !CanErasePureOp(op) || op.result != *id || op.use_count != 1 || op.first_use.value >= graph.uses.size())
    return false;
  const auto& use = graph.uses[op.first_use.value];
  return use.life == ValueLife::kLive && use.role == OperandRole::kInput && use.purpose == ReadPurpose::kOperand &&
      use.operand == ValueOperand{SpecialValue::kNull};
}

// VerifyStaged proves that no observer can see the receiver before
// the final successful write. Each step can therefore replace a private
// prefix consisting exclusively of ordinary enumerable own data. Only the
// incoming spread is observable, and stays at the original operation.
inline bool PrivateLiteralSteps(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, const ObjectInit& object) {
  if (!object.requires_native || object.form != LiteralForm::kStatements ||
      object.indexed_first || !ObjectSpreads(plan.call_spread_contract)) return false;
  const auto index = object.allocation.value;
  const auto& allocation = graph.ops[index];
  const auto& placement = plan.operations[index];
  if (!analysis::IsValueOperation<analysis::ValueObjectAllocation>(allocation.operation) ||
      !allocation.result || placement.kind != EvaluationKind::kRoot ||
      !placement.temporary || placement.consumer ||
      (!plan.logical_objects.empty() && plan.logical_objects[index])) return false;
  for (const auto& site : plan.object_definitions)
    if (site.creation == object.allocation) return false;
  bool null_prototype = false;
  for (const auto id : std::span(plan.literals->definitions).subspan(object.first, object.count)) {
    const auto& op = graph.ops[id.value];
    const auto& step = plan.operations[id.value];
    if (step.kind != EvaluationKind::kRoot || step.consumer || step.temporary ||
        !op.use_count || ResolveEvaluationOperand(plan, graph.uses[op.first_use.value].operand) !=
            analysis::ValueOperand{*allocation.result}) return false;
    if (const auto* copy = std::get_if<analysis::ValueCopyProperties>(&op.operation)) {
      if (copy->kind == analysis::ObjectMutationKind::kSetPrototype) {
        // The first successful setter creates a private null-prototype
        // object. VerifyStaged checks that it dominates every later field.
        // Plain named assignment then cannot invoke an inherited setter.
        // Spreading the prefix again would lose the prototype.
        if (id != plan.literals->definitions[object.first] || op.use_count != 2 ||
            std::get<analysis::ValueObjectAllocation>(allocation.operation).literal ||
            !IsNullPrototypeValue(graph, ResolveEvaluationOperand(plan, graph.uses[op.first_use.value + 1].operand)))
          return false;
        null_prototype = true;
      } else if (null_prototype || copy->kind != analysis::ObjectMutationKind::kCopyProperties) return false;
      if (!op.result ||
          ResolveEvaluationOperand(plan, *op.result) != analysis::ValueOperand{*allocation.result}) return false;
    } else if (const auto* named = std::get_if<analysis::ValueOwnWrite>(&op.operation)) {
      if (named->name_setting != analysis::PropertyNameSetting::kNone) return false;
    } else if (const auto* computed = std::get_if<analysis::ValueComputedOwnWrite>(&op.operation)) {
      if (null_prototype || computed->name_setting != analysis::PropertyNameSetting::kNone) return false;
    } else return false;
  }
  return true;
}

// Called only for independently verified plans, after the all-or-none check.
inline bool PrivateLiteralStep(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::OpId id) {
  if (!plan.literals || !IsStagedLiteral(&*plan.literals, id) ||
      plan.operations[id.value].kind != EvaluationKind::kRoot) return false;
  const auto input = ResolveEvaluationOperand(plan, graph.uses[graph.ops[id.value].first_use.value].operand);
  const auto* base = std::get_if<analysis::ValueId>(&input);
  if (!base) return false;
  const auto* origin = std::get_if<analysis::OpResult>(&graph.values[base->value].origin);
  if (!origin) return false;
  const auto& objects = plan.literals->objects;
  const auto found = std::lower_bound(objects.begin(), objects.end(), origin->op,
      [](const auto& object, auto allocation) { return object.allocation < allocation; });
  if (found == objects.end() || found->allocation != origin->op ||
      !found->requires_native || found->indexed_first || !found->count) return false;
  const auto first = plan.literals->definitions[found->first];
  const auto* copy = std::get_if<analysis::ValueCopyProperties>(&graph.ops[first.value].operation);
  return !copy || copy->kind != analysis::ObjectMutationKind::kSetPrototype || id == first;
}
}  // namespace abcd::source
#endif
