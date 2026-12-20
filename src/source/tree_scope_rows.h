// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_TREE_SCOPE_ROWS_H_
#define ABCD_SOURCE_TREE_SCOPE_ROWS_H_

#include "tree_structure.h"
#include "../phase_arena.h"
#include <memory_resource>

namespace abcd::source {
// The same ownership and lexical checks as VerifyTreeStructure. Only the
// enclosing synchronous pass borrows these rows, never a published tree.
struct TreeScopeRows {
  explicit TreeScopeRows(PhaseArena& arena) : expression_scopes(&arena) {}
  TreeScopeRows(TreeScopeRows&&) = default;
  std::pmr::vector<ScopeId> expression_scopes;
  std::size_t maximum_depth = 0;
  bool requires_ark_generator = false;
};
[[nodiscard]] std::variant<TreeScopeRows, TreeStructureError> VerifyTreeScopes(
    const FunctionTree&, PhaseArena&, const GlobalScope* destination = nullptr,
    TreeCensusFailure* census = nullptr);
}  // namespace abcd::source
#endif
