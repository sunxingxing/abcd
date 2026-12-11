// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CARRIED_DECLARATIONS_H_
#define ABCD_SOURCE_CARRIED_DECLARATIONS_H_

#include "abcd/source/source_tree.h"

namespace abcd::source {

// One private pending value per invocation, reset at every original first
// allocation. Closures capture the fresh local, never the pending binding.
template <class Emit>
ExprId EmitCarriedSeed(SymbolId pending, TreeOriginId origin, Emit&& emit) {
  const auto hole = emit(TreeLiteral{UndefinedLiteral{}}, origin);
  return emit(AssignmentExpr{SymbolTarget{pending}, hole}, origin);
}

template <class Emit>
DeclarationStmt EmitCarriedDeclaration(SymbolId state, SymbolId pending,
                                      TreeOriginId loop, Emit&& emit) {
  return {state, emit(SymbolExpr{pending}, loop)};
}

// The callers independently prove the allocation, loop and transfer ports.
// Match syntax at their exact statements; these checks establish a fresh
// mutable declaration, not merely a reference with the same spelling.
[[nodiscard]] bool IsCarriedPending(const FunctionTree&, SymbolId pending);
[[nodiscard]] bool VerifyCarriedPending(const FunctionTree&, StmtId declaration,
                                        SymbolId pending);
[[nodiscard]] bool VerifyCarriedSeed(const FunctionTree&, StmtId statement,
                                     SymbolId pending, TreeOriginId allocation);
// Return the saved-value occurrence for the raw restore operand verifier.
[[nodiscard]] std::optional<ExprId> CarriedRestoreInput(
    const FunctionTree&, ExprId expression, SymbolId pending, TreeOriginId restore);
[[nodiscard]] bool VerifyCarriedDeclaration(const FunctionTree&, StmtId loop,
                                            std::uint32_t ordinal, StmtId declaration,
                                            SymbolId state, SymbolId pending);

}  // namespace abcd::source
#endif
