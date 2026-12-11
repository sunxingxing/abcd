// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "carried_declarations.h"

namespace abcd::source {
bool IsCarriedPending(const FunctionTree& tree, SymbolId id) {
  if (id.value >= tree.symbols.size()) return false;
  const auto& symbol = tree.symbols[id.value];
  return symbol.scope == tree.body_scope && symbol.kind == BindingKind::kCompilerTemporary &&
      symbol.declaration == DeclarationKind::kLet && symbol.evidence == NameEvidence::kSynthesized &&
      symbol.temporary == TemporaryReason::kEnvironmentCarry;
}

bool VerifyCarriedPending(const FunctionTree& tree, StmtId id, SymbolId pending) {
  if (!IsCarriedPending(tree, pending) || id.value >= tree.statements.size()) return false;
  const auto& statement = tree.statements[id.value];
  const auto* decl = std::get_if<DeclarationStmt>(&statement.statement);
  if (!decl || decl->symbol != pending || decl->initializer || statement.origin.value >= tree.origins.size())
    return false;
  const auto* origin = std::get_if<BindingOrigin>(&tree.origins[statement.origin.value]);
  return origin && origin->symbol == pending;
}

bool VerifyCarriedSeed(const FunctionTree& tree, StmtId id, SymbolId pending,
                       TreeOriginId allocation) {
  if (id.value >= tree.statements.size()) return false;
  const auto& statement = tree.statements[id.value];
  const auto* expression = std::get_if<ExpressionStmt>(&statement.statement);
  if (!expression || statement.origin != allocation) return false;
  const auto input = CarriedRestoreInput(tree, expression->expression, pending, allocation);
  if (!input) return false;
  const auto& value = tree.expressions[input->value];
  const auto* literal = std::get_if<TreeLiteral>(&value.expression);
  return value.origin == allocation && literal && std::holds_alternative<UndefinedLiteral>(*literal);
}

std::optional<ExprId> CarriedRestoreInput(const FunctionTree& tree, ExprId expression,
                                        SymbolId pending, TreeOriginId restore) {
  if (!IsCarriedPending(tree, pending) || expression.value >= tree.expressions.size() ||
      restore.value >= tree.origins.size()) return {};
  const auto& root = tree.expressions[expression.value];
  const auto* assignment = std::get_if<AssignmentExpr>(&root.expression);
  if (!assignment || root.origin != restore || assignment->lookup != analysis::PropertyLookup::kObject ||
      assignment->value.value >= tree.expressions.size()) return {};
  const auto* target = std::get_if<SymbolTarget>(&assignment->target);
  if (!target || target->symbol != pending) return {};
  return assignment->value;
}

bool VerifyCarriedDeclaration(const FunctionTree& tree, StmtId loop, std::uint32_t ordinal,
                              StmtId id, SymbolId state, SymbolId pending) {
  if (!IsCarriedPending(tree, pending) || loop.value >= tree.statements.size() ||
      id.value >= tree.statements.size() || state.value >= tree.symbols.size()) return false;
  const auto& wrapper = tree.statements[loop.value];
  const auto* syntax = std::get_if<LoopStmt>(&wrapper.statement);
  if (!syntax || wrapper.origin.value >= tree.origins.size() ||
      !std::holds_alternative<LoopOrigin>(tree.origins[wrapper.origin.value]) ||
      syntax->body.value >= tree.statements.size()) return false;
  const auto& body_node = tree.statements[syntax->body.value];
  const auto* body = std::get_if<BlockStmt>(&body_node.statement);
  if (!body || body_node.origin != wrapper.origin || ordinal >= body->child_count ||
      body->first_child >= tree.children.size() ||
      ordinal >= tree.children.size() - body->first_child ||
      tree.children[body->first_child + ordinal] != id || body->scope.value >= tree.scopes.size()) return false;
  const auto& statement = tree.statements[id.value];
  const auto* decl = std::get_if<DeclarationStmt>(&statement.statement);
  if (!decl || decl->symbol != state || statement.origin != wrapper.origin || !decl->initializer ||
      decl->initializer->value >= tree.expressions.size()) return false;
  const auto& initializer = tree.expressions[decl->initializer->value];
  const auto* read = std::get_if<SymbolExpr>(&initializer.expression);
  const auto& symbol = tree.symbols[state.value];
  return symbol.scope == body->scope && symbol.scope != tree.body_scope &&
      symbol.kind == BindingKind::kLocal && symbol.declaration == DeclarationKind::kLet &&
      !symbol.temporary && read && read->symbol == pending &&
      read->loading == analysis::ModuleLoading::kOrdinary && read->domain == analysis::ModuleDomain::kOrdinary &&
      initializer.origin == wrapper.origin;
}
}  // namespace abcd::source
