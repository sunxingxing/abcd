// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "evaluation_plan.h"
#include "../analysis/register_value_rule.h"
#include "../analysis/value_flow.h"

namespace abcd::source {
bool BooleanEvaluation(const analysis::ValueProgram& graph, const analysis::ValueOperand& operand) {
  return analysis::IsBooleanValue(graph, operand);
}

bool PredicateSnapshot(const analysis::ValueProgram& graph,
    const analysis::ValueOp& consumer, const analysis::ValueOperand& operand) {
  // These VM predicates expand to repeated JS reads unless the operand is
  // already Boolean. Never duplicate an arbitrary expression/getter here.
  const auto shape = DescribeEvaluation(consumer.operation);
  return shape && shape->source == SourceEvaluation::kSnapshotInputs &&
         !BooleanEvaluation(graph, operand);
}
bool NonNaNNumberEvaluation(const analysis::ValueProgram& graph,
                           const analysis::ValueOperand& operand) {
  if (std::holds_alternative<analysis::IntegerLiteral>(operand)) return true;
  if (const auto* number = std::get_if<analysis::Float64Bits>(&operand))
    return analysis::detail::FloatNumberKinds(*number).IsNonNaNNumber();
  const auto* value = std::get_if<analysis::ValueId>(&operand);
  return value && value->value < graph.values.size() &&
      graph.values[value->value].domain.IsNonNaNNumber();
}
bool NumberEvaluation(const analysis::ValueProgram& graph, const analysis::ValueOperand& operand) {
  if (std::holds_alternative<analysis::IntegerLiteral>(operand)) return true;
  if (const auto* number = std::get_if<analysis::Float64Bits>(&operand))
    return analysis::detail::FloatNumberKinds(*number).IsNumber();
  if (const auto* special = std::get_if<analysis::SpecialValue>(&operand))
    return *special == analysis::SpecialValue::kNaN || *special == analysis::SpecialValue::kInfinity;
  const auto* value = std::get_if<analysis::ValueId>(&operand);
  return value && value->value < graph.values.size() && graph.values[value->value].domain.IsNumber();
}
bool LegacyNegationEvaluation(const analysis::ValueProgram& graph, const analysis::ValueOperand& operand,
    analysis::ArithmeticSemantics arithmetic) {
  if (arithmetic == analysis::ArithmeticSemantics::kSourceNumeric) {
    if (std::holds_alternative<analysis::IntegerLiteral>(operand)) return true;
    if (const auto* number = std::get_if<analysis::Float64Bits>(&operand))
      return analysis::detail::FloatNumberKinds(*number).IsLanguage();
    if (const auto* special = std::get_if<analysis::SpecialValue>(&operand))
      return analysis::detail::DescribeScalarValue({analysis::Accumulator{}, analysis::ScalarValue{*special}}).seed.IsLanguage();
    const auto* value = std::get_if<analysis::ValueId>(&operand);
    return value && value->value < graph.values.size() && graph.values[value->value].domain.IsLanguage();
  }
  if (const auto* integer = std::get_if<analysis::IntegerLiteral>(&operand)) return integer->value != INT32_MIN;
  if (std::holds_alternative<analysis::Float64Bits>(operand)) return NonNaNNumberEvaluation(graph, operand);
  if (const auto* special = std::get_if<analysis::SpecialValue>(&operand))
    return analysis::detail::LegacyNegatedNumber(analysis::detail::DescribeScalarValue(
        {analysis::Accumulator{}, analysis::ScalarValue{*special}}).seed).IsLanguage();
  const auto* value = std::get_if<analysis::ValueId>(&operand);
  return value && value->value < graph.values.size() &&
      analysis::detail::LegacyNegatedNumber(graph.values[value->value].domain).IsLanguage();
}
bool NeedsNumericScratch(const analysis::ValueProgram& graph, const analysis::ValueOp& op) {
  const auto* unary = std::get_if<analysis::ValueUnary>(&op.operation);
  if (!unary || op.use_count != 1 || op.first_use.value >= graph.uses.size()) return false;
  return unary->op == analysis::UnaryOperator::kIncrement || unary->op == analysis::UnaryOperator::kDecrement ||
      (unary->op == analysis::UnaryOperator::kToNumeric && !NumberEvaluation(graph, graph.uses[op.first_use.value].operand));
}
}  // namespace abcd::source
