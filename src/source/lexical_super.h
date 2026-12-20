// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_LEXICAL_SUPER_H_
#define ABCD_SOURCE_LEXICAL_SUPER_H_
#include "function_family.h"
namespace abcd::source {
enum class SuperReceiver : std::uint8_t { kThis, kLocal, kCapture };
// Syntax can suppress a receiver operand only when it is a direct binding
// read. Original operand checks retain the read, and publication separately
// proves its initialization and identity wherever it is stored.
inline std::optional<SuperReceiver> SuperReceiverForm(const FunctionTree& tree, ExprId base) {
  const bool own = (tree.home_object == HomeObjectBinding::kObject && IsMethodCallable(tree.callable)) ||
      (tree.home_object == HomeObjectBinding::kClass &&
      (IsMethodCallable(tree.callable) || tree.callable == CallableKind::kBaseConstructor ||
       tree.callable == CallableKind::kDerivedConstructor));
  const bool lexical = tree.home_object == HomeObjectBinding::kLexicalClass && IsArrowCallable(tree.callable);
  if ((!own && !lexical) || base.value >= tree.expressions.size()) return {};
  const auto& expression = tree.expressions[base.value].expression;
  if (const auto* receiver = std::get_if<ThisExpr>(&expression); own && receiver && receiver->owner == tree.owner)
    return SuperReceiver::kThis;
  const auto* symbol = std::get_if<SymbolExpr>(&expression);
  if (!symbol || symbol->symbol.value >= tree.symbols.size()) return {};
  const auto kind = tree.symbols[symbol->symbol.value].kind;
  if (kind == BindingKind::kLocal || kind == BindingKind::kCompilerTemporary) return SuperReceiver::kLocal;
  if (lexical && kind == BindingKind::kCapture) return SuperReceiver::kCapture;
  return {};
}
inline std::optional<ExprId> SuperPropertyBase(const TreeExpression& expression) {
  if (const auto* member = std::get_if<MemberExpr>(&expression);
      member && member->lookup == analysis::PropertyLookup::kSuper) return member->base;
  if (const auto* store = std::get_if<AssignmentExpr>(&expression);
      store && store->lookup == analysis::PropertyLookup::kSuper)
    if (const auto* member = std::get_if<MemberTarget>(&store->target)) return member->base;
  return {};
}
// Requires structurally/semantically checked trees, capture aliases and family
// layout. Does not replace those premises or file-backed creation-kind checks.
// The file-backed caller may supply original-creation receiver identities
// ordered by function and capture symbol. They include all descendant writes.
// Other captures use the sparse identity join over all source writes.
[[nodiscard]] std::variant<std::monostate, FamilyError> VerifyFamilySuper(
    const ConstructedFamily&,
    std::span<const CapturedReceiverIdentity> receivers = {});
[[nodiscard]] std::variant<std::monostate, FamilyError> VerifyStandaloneSuper(
    const FunctionTree&, const OriginalFlow*);
}
#endif
