// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_SOURCE_PRIVATE_LITERAL_STEPS_H_
#define ABCD_SOURCE_PRIVATE_LITERAL_STEPS_H_

#include "evaluation_plan.h"

namespace abcd::source {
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
  for (const auto id : std::span(plan.literals->definitions).subspan(object.first, object.count)) {
    const auto& op = graph.ops[id.value];
    const auto& step = plan.operations[id.value];
    if (step.kind != EvaluationKind::kRoot || step.consumer || step.temporary ||
        !op.use_count || ResolveEvaluationOperand(plan, graph.uses[op.first_use.value].operand) !=
            analysis::ValueOperand{*allocation.result}) return false;
    if (const auto* copy = std::get_if<analysis::ValueCopyProperties>(&op.operation)) {
      if (copy->kind != analysis::ObjectMutationKind::kCopyProperties || !op.result ||
          ResolveEvaluationOperand(plan, *op.result) != analysis::ValueOperand{*allocation.result}) return false;
    } else if (const auto* named = std::get_if<analysis::ValueOwnWrite>(&op.operation)) {
      if (named->name_setting != analysis::PropertyNameSetting::kNone) return false;
    } else if (const auto* computed = std::get_if<analysis::ValueComputedOwnWrite>(&op.operation)) {
      if (computed->name_setting != analysis::PropertyNameSetting::kNone) return false;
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
  return found != objects.end() && found->allocation == origin->op &&
      found->requires_native && !found->indexed_first;
}
}  // namespace abcd::source
#endif
