#ifndef ABCD_SOURCE_LEXICAL_SUPER_H_
#define ABCD_SOURCE_LEXICAL_SUPER_H_
#include "function_family.h"
namespace abcd::source {
// A conditional syntax obligation, never a receiver-identity proof. Original
// operand/capture correspondence still checks this exact initialized read;
// VerifyFamilySuper closes the home ancestry and all transitive writes.
inline bool LexicalSuperReceiver(const FunctionTree& tree, ExprId base) {
  if (tree.home_object != HomeObjectBinding::kLexicalClass ||
      !IsArrowCallable(tree.callable) || base.value >= tree.expressions.size()) return false;
  const auto* symbol = std::get_if<SymbolExpr>(&tree.expressions[base.value].expression);
  return symbol && symbol->symbol.value < tree.symbols.size() &&
      tree.symbols[symbol->symbol.value].kind == BindingKind::kCapture;
}
// Requires structurally/semantically checked trees, capture aliases and family
// layout. Does not replace those premises or file-backed creation-kind checks.
// The file-backed caller may supply original-creation receiver identities
// ordered by function and capture symbol. They include all descendant writes.
// Other captures use the sparse identity join over all source writes.
[[nodiscard]] std::variant<analysis::SemanticBudget, FamilyError> VerifyFamilySuper(
    const ConstructedFamily&, analysis::SemanticBudget = {},
    std::span<const CapturedReceiverIdentity> receivers = {});
}
#endif
