#ifndef ABCD_SOURCE_STATIC_ELEMENTS_H_
#define ABCD_SOURCE_STATIC_ELEMENTS_H_

#include "statement_children.h"

namespace abcd::source {
// Input has passed structural checks and contains no local bindings. The
// result marks lexical sequences that can print directly as class elements.
inline std::vector<std::uint8_t> PlanStaticElementSequences(
    const FunctionTree& tree, TreeCheckBudget& budget) {
  std::vector<std::uint8_t> sequences;
  std::size_t definitions = 0;
  for (const auto& expression : tree.expressions) {
    budget.Step();
    definitions += std::holds_alternative<FieldDefinitionExpr>(expression.expression);
  }
  if (!definitions) return {};
  // Native class elements execute in source order. With no local bindings
  // (checked by Direct), unlabelled lexical sequences have no environment
  // shared across elements. Preserve every opaque statement in a static
  // block and every own-property definition as a native field. Never lower
  // definitions to assignment or move them out of control/handler regions.
  // Conditional/repeated definitions need a different source representation;
  // they are a printer gap, not a restriction on valid VM programs.
  budget.Array(sequences, tree.statements.size());
  std::vector<StmtId> pending;
  budget.Array(pending, tree.statements.size());
  std::size_t begin = 0, end = 1, represented = 0;
  pending[0] = tree.body;
  while (begin != end) {
    budget.Step();
    const auto id = pending[begin++];
    const auto& statement = tree.statements[id.value].statement;
    if (const auto* block = std::get_if<BlockStmt>(&statement); block && !block->label) {
      sequences[id.value] = true;
      StatementChildren(tree, id, [&](StmtId child) { budget.Step(); pending[end++] = child; });
    } else if (const auto* value = std::get_if<ExpressionStmt>(&statement);
               value && std::holds_alternative<FieldDefinitionExpr>(tree.expressions[value->expression.value].expression)) {
      ++represented;
    }
  }
  if (represented != definitions || !sequences[tree.body.value])
    throw TreeStructureError::kUnsupportedSyntax;
  return sequences;
}
}  // namespace abcd::source
#endif
