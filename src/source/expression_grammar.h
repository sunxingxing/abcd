// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EXPRESSION_GRAMMAR_H_
#define ABCD_SOURCE_EXPRESSION_GRAMMAR_H_
#include "abcd/source/source_tree.h"
namespace abcd::source {
enum class ExpressionGrammarCategory { kExpression, kClassElement, kArrayPatternProtocol };
// ECMA-262 ClassElement/FieldDefinition is not an Expression, even though the
// semantic tree carries its receiver/value in the expression arena. Programs
// for comma/conditional/loop headers must preserve this grammar boundary.
inline ExpressionGrammarCategory GrammarCategory(const TreeExpression& expression) {
  if (std::holds_alternative<FieldDefinitionExpr>(expression)) return ExpressionGrammarCategory::kClassElement;
  if (std::holds_alternative<ArrayPatternExpr>(expression)) return ExpressionGrammarCategory::kArrayPatternProtocol;
  return ExpressionGrammarCategory::kExpression;
}

// A normalized array action is printable only as part of its verified
// statement surface. The binding write can carry that action as its RHS.
inline ExpressionGrammarCategory StatementGrammarCategory(const FunctionTree& tree, ExprId id) {
  const auto& expression = tree.expressions[id.value].expression;
  if (const auto* assignment = std::get_if<AssignmentExpr>(&expression);
      assignment && GrammarCategory(tree.expressions[assignment->value.value].expression) ==
          ExpressionGrammarCategory::kArrayPatternProtocol) return ExpressionGrammarCategory::kArrayPatternProtocol;
  return GrammarCategory(expression);
}
}
#endif
