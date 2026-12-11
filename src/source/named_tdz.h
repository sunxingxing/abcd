// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_NAMED_TDZ_H_
#define ABCD_SOURCE_NAMED_TDZ_H_

#include "abcd/source/scalar_expression.h"
#include "expression_constants.h"

namespace abcd::source {
// The caller proves that the predicate represents this operand's Hole and
// that the value is the original successful read. Flow still owns their
// placement, evaluation order and exception handler. The destination must
// independently admit JavaScript class-heritage syntax before construction.
struct NamedTdzOperands {
  ExprId hole_test;
  ExprId initialized_value;
};
enum class NamedTdzError : std::uint8_t { kGuard, kConstant, kExpression };

[[nodiscard]] inline std::optional<NamedTdzError> VerifyNamedTdzExpression(
    const analysis::ValueProgram& graph, analysis::OpId guard,
    const ExpressionConstants& constants, const FunctionTree& tree,
    ExprId expression, abc::PoolIndex slot) {
  if (tree.identity.contract != SourceContract::kLanguageSourceV10 ||
      tree.value_revision != graph.revision || tree.cfg_revision != graph.cfg_revision ||
      guard.value >= graph.ops.size()) return NamedTdzError::kGuard;
  const auto& op = graph.ops[guard.value];
  if (op.life != analysis::ValueLife::kLive || op.origin.value >= graph.origins.size())
    return NamedTdzError::kGuard;
  const auto& raw_site = graph.origins[op.origin.value];
  if (raw_site.disposition != analysis::OriginDisposition::kRetained) return NamedTdzError::kGuard;

  if (guard.value >= constants.operations.size()) return NamedTdzError::kConstant;
  const auto* indexed = std::get_if<std::shared_ptr<const NamedTdzConstant>>(&constants.operations[guard.value]);
  if (!indexed || !*indexed) return NamedTdzError::kConstant;
  const auto& name = **indexed;
  if (name.original != slot || name.name.value >= tree.texts.size() || !name.spelling ||
      tree.texts[name.name.value] != *name.spelling || !IsSourceIdentifier(std::u16string_view{*name.spelling}))
    return NamedTdzError::kConstant;

  if (expression.value >= tree.expressions.size()) return NamedTdzError::kExpression;
  const auto& branch = tree.expressions[expression.value];
  const auto* tdz = std::get_if<NamedTdzExpr>(&branch.expression);
  if (!tdz || tdz->name != name.name || branch.origin.value >= tree.origins.size())
    return NamedTdzError::kExpression;
  const auto* site = std::get_if<OriginalSite>(&tree.origins[branch.origin.value]);
  if (!site || site->site != raw_site.site || site->pc != raw_site.pc ||
      site->original != raw_site.original) return NamedTdzError::kExpression;
  return {};
}

[[nodiscard]] inline std::optional<NamedTdzError> VerifyNamedTdzGuard(
    const analysis::ValueProgram& graph, analysis::OpId guard,
    const ExpressionConstants& constants, const FunctionTree& tree,
    ExprId expression, NamedTdzOperands operands) {
  if (guard.value >= graph.ops.size()) return NamedTdzError::kGuard;
  const auto& op = graph.ops[guard.value];
  const auto* raw = std::get_if<analysis::ValueGuard>(&op.operation);
  using Effect = analysis::LanguageEffect;
  using Completion = analysis::ExceptionalCompletion;
  if (!raw || !raw->name || op.result || op.use_count != 1 ||
      op.normal != Effect::kGuard || op.before_throw != Effect::kGuard ||
      op.exceptional != Completion::kMayThrow) return NamedTdzError::kGuard;
  if (expression.value >= tree.expressions.size() || operands.hole_test.value >= tree.expressions.size() ||
      operands.initialized_value.value >= tree.expressions.size()) return NamedTdzError::kExpression;
  const auto* guard_expr = std::get_if<ConditionalExpr>(&tree.expressions[expression.value].expression);
  if (!guard_expr || guard_expr->condition != operands.hole_test || guard_expr->alternate != operands.initialized_value)
    return NamedTdzError::kExpression;
  return VerifyNamedTdzExpression(graph, guard, constants, tree, guard_expr->consequent, *raw->name);
}
}  // namespace abcd::source
#endif
