// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_TREE_GLOBALS_H_
#define ABCD_SOURCE_TREE_GLOBALS_H_

#include "abcd/source/global_reference.h"
#include "abcd/source/source_tree.h"

namespace abcd::source {
// The pinned compiler emits the checked name store for a strict assignment
// to a free identifier. Scope verification still has to prove that the
// identifier is free in the actual destination. Script declarations and
// var stores require their own ownership proof.
[[nodiscard]] inline bool IsStrictGlobalNameWrite(const FunctionTree& tree,
                                                  const GlobalNameExpr& access) {
  return GlobalScripts(tree.identity.contract) && tree.strictness == Strictness::kStrict &&
      access.operation == analysis::GlobalOp::kWriteName && access.declaration == GlobalDeclaration::kNone;
}
enum class TreeGlobalError : std::uint8_t { kMissingContext, kName, kShadowed, kResourceLimit, kWorkLimit, kStructure };
struct TreeGlobals { std::size_t allocated_bytes; std::uint64_t work; };
// GlobalScope is the existing caller-proven complete generated enclosure, not
// inferred from ABC global names. No context admits only trees without globals.
// Its record-owned sorted indexes are borrowed, never rescanned per method.
// Recheck at every publication into a new enclosure; do not cache this report
// as a transferable certificate. Scratch borrows names only during this call.
// Local names are resolved by the common structure traversal at each actual
// expression scope; a function-wide name union is not a lexical proof.
[[nodiscard]] std::variant<TreeGlobals, TreeGlobalError> VerifyTreeGlobals(
    const FunctionTree& tree, const GlobalScope* scope,
    analysis::SemanticBudget budget = {});
}  // namespace abcd::source
#endif
