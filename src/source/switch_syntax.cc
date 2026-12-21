// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "switch_syntax.h"
#include "predicate_facts.h"

#include "expression_children.h"
namespace abcd::source {
const BinaryExpr& SwitchComparison(const FunctionTree& tree,
                                   const SwitchCaseStmt& clause) {
  RequireTree(clause.condition.has_value(), TreeStructureError::kUnsupportedSyntax);
  const auto predicate = InspectStrictPredicate(tree, *clause.condition);
  RequireTree(predicate && predicate->true_on_equal, TreeStructureError::kUnsupportedSyntax);
  return *predicate->operands;
}
SwitchSyntax VerifySwitchSyntax(const FunctionTree& tree,
                                const SwitchStmt& node) {
  RequireTree(node.body.value < tree.statements.size(),
              TreeStructureError::kRange);
  const auto* body =
      std::get_if<BlockStmt>(&tree.statements[node.body.value].statement);
  RequireTree(body && body->first_child <= tree.children.size() &&
                  body->child_count <= tree.children.size() - body->first_child,
              TreeStructureError::kRange);
  std::optional<SwitchSyntax> syntax;
  bool seen_default = false, predicate_cases = false;
  for (std::uint32_t i = 0; i < body->child_count; ++i) {
    const auto s = tree.children[body->first_child + i];
    RequireTree(s.value < tree.statements.size(), TreeStructureError::kRange);
    const auto* c =
        std::get_if<SwitchCaseStmt>(&tree.statements[s.value].statement);
    RequireTree(c, TreeStructureError::kUnsupportedSyntax);
    if (!c->condition) {
      RequireTree(!seen_default && !c->matched && !c->missed && c->discriminant_on_left,
                  TreeStructureError::kUnsupportedSyntax);
      seen_default = true;
      continue;
    }
    predicate_cases |= !c->discriminant_on_left || c->matched || c->missed;
    const auto& cmp = SwitchComparison(tree, *c);
    const auto discriminant = c->discriminant_on_left ? cmp.left : cmp.right;
    RequireTree(discriminant.value < tree.expressions.size(),
                TreeStructureError::kRange);
    const auto& expression = tree.expressions[discriminant.value].expression;
    std::optional<SymbolId> cache;
    if (const auto* ref = std::get_if<SymbolExpr>(&expression))
      cache = ref->symbol;
    else if (!syntax)
      if (const auto* assignment = std::get_if<AssignmentExpr>(&expression))
        if (const auto* target = std::get_if<SymbolTarget>(&assignment->target))
          cache = target->symbol;
    RequireTree(cache && cache->value < tree.symbols.size(),
                TreeStructureError::kBinding);
    const auto& binding = tree.symbols[cache->value];
    RequireTree(binding.kind == BindingKind::kCompilerTemporary ||
                    binding.kind == BindingKind::kParameter,
                TreeStructureError::kBinding);
    if (!syntax)
      syntax = SwitchSyntax{discriminant, *cache};
    else
      RequireTree(syntax->cache == *cache, TreeStructureError::kBinding);
  }
  RequireTree(syntax.has_value() && tree.strictness == Strictness::kStrict &&
                  node.predicate_cases == predicate_cases,
              TreeStructureError::kUnsupportedSyntax);
  // This check is shared once by structure and recovery. A cache is never a
  // mutable outer binding or observable property; capture could expose writes.
  return *syntax;
}
void VerifyAllSwitchSyntax(const FunctionTree& tree) {
  bool any = false, any_case = false;
  for (const auto& s : tree.statements) {
    any |= std::holds_alternative<SwitchStmt>(s.statement);
    any_case |= std::holds_alternative<SwitchCaseStmt>(s.statement);
  }
  if (!any) {
    RequireTree(!any_case, TreeStructureError::kUnsupportedSyntax);
    return;
  }
  std::vector<std::uint8_t> owned_clauses;
  owned_clauses.resize(tree.statements.size());
  std::vector<std::uint8_t> captured;
  captured.resize(tree.symbols.size());
  for (const auto symbol : tree.closure_captures) {
    RequireTree(symbol.value < captured.size(), TreeStructureError::kRange);
    captured[symbol.value] = 1;
  }
  struct Check {
    ExprId expression;
    SymbolId cache;
  };
  std::vector<Check> stack;
  stack.resize(tree.expressions.size());
  for (const auto& s : tree.statements)
    if (const auto* sw = std::get_if<SwitchStmt>(&s.statement)) {
      const auto syntax = VerifySwitchSyntax(tree, *sw);
      RequireTree(!captured[syntax.cache.value], TreeStructureError::kBinding);
      const auto& body =
          std::get<BlockStmt>(tree.statements[sw->body.value].statement);
      std::size_t size = 0;
      for (std::uint32_t c = 0; c < body.child_count; ++c) {
        const auto id = tree.children[body.first_child + c];
        RequireTree(!owned_clauses[id.value], TreeStructureError::kOwnership);
        owned_clauses[id.value] = 1;
        const auto& clause =
            std::get<SwitchCaseStmt>(tree.statements[id.value].statement);
        for (const auto expression : {clause.condition, clause.matched, clause.missed})
          if (expression) {
            RequireTree(size < stack.size(), TreeStructureError::kOwnership);
            stack[size++] = {*expression, syntax.cache};
          }
      }
      while (size) {
        const auto item = stack[--size];
        RequireTree(item.expression.value < tree.expressions.size(),
                    TreeStructureError::kRange);
        const auto& expr = tree.expressions[item.expression.value].expression;
        if (const auto* a = std::get_if<AssignmentExpr>(&expr))
          if (const auto* t = std::get_if<SymbolTarget>(&a->target))
            RequireTree(t->symbol != item.cache ||
                            item.expression == syntax.discriminant,
                        TreeStructureError::kBinding);
        if (const auto* u = std::get_if<UpdateExpr>(&expr))
          RequireTree(u->symbol != item.cache, TreeStructureError::kBinding);
        VisitExpressionChildren(tree, expr, [&](ExprId child) {
          RequireTree(size < stack.size(), TreeStructureError::kOwnership);
          stack[size++] = {child, item.cache};
        });
      }
    }
  for (std::size_t i = 0; i < tree.statements.size(); ++i) {
    RequireTree(
        bool(owned_clauses[i]) == std::holds_alternative<SwitchCaseStmt>(
                                      tree.statements[i].statement),
        TreeStructureError::kOwnership);
  }
}
}  // namespace abcd::source
