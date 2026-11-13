#ifndef ABCD_SOURCE_EXPRESSION_GRAMMAR_H_
#define ABCD_SOURCE_EXPRESSION_GRAMMAR_H_
#include "abcd/source/source_tree.h"
namespace abcd::source {
enum class ExpressionGrammarCategory { kExpression, kClassElement };
// ECMA-262 ClassElement/FieldDefinition is not an Expression, even though the
// semantic tree carries its receiver/value in the expression arena. Programs
// for comma/conditional/loop headers must preserve this grammar boundary.
inline ExpressionGrammarCategory GrammarCategory(const TreeExpression& expression) {
  return std::holds_alternative<FieldDefinitionExpr>(expression)?
      ExpressionGrammarCategory::kClassElement:ExpressionGrammarCategory::kExpression;
}
}
#endif
