// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PREDICATE_FACTS_H_
#define ABCD_SOURCE_PREDICATE_FACTS_H_

#include "abcd/analysis/value_ir.h"
#include "abcd/source/source_tree.h"

namespace abcd::source {

// Truth of a strict comparison when its two inputs match. Absence includes
// coercive equality. This describes a test, never its operand availability,
// repeatability, or permission to move an evaluation across a guard.
constexpr std::optional<bool> TruthOnEquality(analysis::BinaryOperator operation) {
  using Op = analysis::BinaryOperator;
  if (operation == Op::kStrictEqual) return true;
  if (operation == Op::kStrictNotEqual) return false;
  return {};
}

inline std::optional<bool> TruthOnEquality(const analysis::ValueOp& op) {
  const auto* binary = std::get_if<analysis::ValueBinary>(&op.operation);
  return binary && op.use_count == 2 ? TruthOnEquality(binary->op) : std::nullopt;
}

// Keep the original comparison and its evaluation site. Consumers check
// projection ownership of both the outer negation and the inner expression.
struct StrictPredicate {
  ExprId comparison;
  const BinaryExpr* operands;
  bool true_on_equal;
};

inline std::optional<StrictPredicate> InspectStrictPredicate(const FunctionTree& tree, ExprId id) {
  if (id.value >= tree.expressions.size()) return {};
  const auto* negation = std::get_if<UnaryExpr>(&tree.expressions[id.value].expression);
  if (negation) {
    if (negation->operation != TreeUnary::kNot || negation->operand.value >= tree.expressions.size())
      return {};
    id = negation->operand;
  }
  const auto* binary = std::get_if<BinaryExpr>(&tree.expressions[id.value].expression);
  if (!binary) return {};
  const auto polarity = TruthOnEquality(binary->operation);
  if (!polarity) return {};
  return StrictPredicate{id, binary, *polarity != (negation != nullptr)};
}
}  // namespace abcd::source
#endif
