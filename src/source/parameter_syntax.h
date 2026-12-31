// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PARAMETER_SYNTAX_H_
#define ABCD_SOURCE_PARAMETER_SYNTAX_H_

#include "abcd/source/source_tree.h"

namespace abcd::source {
// Syntax only. The signature owner independently checks the original
// initializer, receiver, property reference and invocation-time effects.
inline bool SupportedParameterInitializer(const FunctionTree& tree,
                                          const TreeExpression& expression) {
  if (tree.parameter_expressions || std::holds_alternative<TreeLiteral>(expression) ||
      std::holds_alternative<FunctionExpr>(expression)) return true;
  if (tree.phased_defaults && std::holds_alternative<MemberExpr>(expression)) return true;
  if ((tree.phased_defaults || !tree.signature.empty()) &&
      (std::holds_alternative<EmptyObjectExpr>(expression) ||
       std::holds_alternative<EmptyArrayExpr>(expression))) return true;
  const auto* captured = std::get_if<SymbolExpr>(&expression);
  return captured && captured->symbol.value < tree.symbols.size() &&
      (tree.symbols[captured->symbol.value].kind == BindingKind::kCapture ||
       (tree.phased_defaults && tree.symbols[captured->symbol.value].kind == BindingKind::kModule));
}
}  // namespace abcd::source
#endif
