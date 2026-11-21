#include "evaluation_plan.h"
#include "../analysis/register_value_rule.h"

namespace abcd::source {
namespace {
bool Boolean(analysis::UnaryOperator op) {
  using U = analysis::UnaryOperator;
  switch (op) {
    case U::kToBoolean: case U::kLogicalNot: case U::kFalseOrZero:
    case U::kTrueOrNonzeroNumber: return true;
    case U::kTemplateObject: case U::kToPropertyKey:
    case U::kLegacyNegate: case U::kNegate: case U::kBitNot: case U::kTypeOf: case U::kToNumber:
    case U::kToNumeric: case U::kIncrement: case U::kDecrement: return false;
  }
  return false;
}
bool Boolean(analysis::BinaryOperator op) {
  using B = analysis::BinaryOperator;
  switch (op) {
    case B::kEqual: case B::kNotEqual: case B::kLess: case B::kLessEqual:
    case B::kGreater: case B::kGreaterEqual: case B::kStrictEqual:
    case B::kStrictNotEqual: case B::kInstanceOf: case B::kIn: return true;
    case B::kAdd: case B::kSubtract: case B::kMultiply: case B::kDivide:
    case B::kRemainder: case B::kExponent: case B::kShiftLeft:
    case B::kShiftRightUnsigned: case B::kShiftRightSigned:
    case B::kBitAnd: case B::kBitOr: case B::kBitXor: return false;
  }
  return false;
}
bool IsBooleanLiteral(const analysis::ValueOperand& operand) {
  const auto* value = std::get_if<analysis::SpecialValue>(&operand);
  return value && (*value == analysis::SpecialValue::kTrue || *value == analysis::SpecialValue::kFalse);
}
}  // namespace

bool BooleanEvaluation(const analysis::ValueProgram& graph, const analysis::ValueOperand& operand) {
  if (IsBooleanLiteral(operand)) return true;
  const auto* value = std::get_if<analysis::ValueId>(&operand);
  if (!value || value->value >= graph.values.size()) return false;
  // Fresh common value flow carries exact Boolean through copies and unanimous
  // phi/SCC joins. This is a result fact only: scheduling still owns effects,
  // catch snapshots and execution count. Null's numeric 0/1 refinement is not
  // Boolean, so it must keep the original VM predicate semantics.
  if (graph.values[value->value].domain.IsBoolean()) return true;
  const auto* result = std::get_if<analysis::OpResult>(&graph.values[value->value].origin);
  if (!result || result->op.value >= graph.ops.size()) return false;
  const auto& op = graph.ops[result->op.value];
  if (const auto* unary = std::get_if<analysis::ValueUnary>(&op.operation)) return Boolean(unary->op);
  if (const auto* binary = std::get_if<analysis::ValueBinary>(&op.operation)) return Boolean(binary->op);
  return std::holds_alternative<analysis::ValueCopy>(op.operation) && op.use_count == 1 &&
      op.first_use.value < graph.uses.size() && IsBooleanLiteral(graph.uses[op.first_use.value].operand);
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
