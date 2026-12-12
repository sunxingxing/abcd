// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_TREE_STRUCTURE_H_
#define ABCD_SOURCE_TREE_STRUCTURE_H_

#include "abcd/source/source_tree.h"
#include "abcd/source/tree_failure.h"

namespace abcd::source {
struct GlobalScope;
// Source-name retention in one projection, distinct from value liveness/TDZ.
enum class SourceBindingPresence : std::uint8_t {kRetained,kElided};
struct SourceSpellingId {std::uint32_t value=0;auto operator<=>(const SourceSpellingId&)const=default;};
struct TreeStructure {
  analysis::IrRevision value_revision;
  analysis::CfgRevision cfg_revision;
  std::size_t maximum_depth = 0;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  // Checker temporaries are dead on return. The returned scopes are still live.
  std::size_t retained_bytes = 0;
  // Indexed by ExprId, recorded during the same ownership/scope traversal.
  // Required for creation-point enclosure checks across function boundaries;
  // a function-wide union of bindings incorrectly includes sibling blocks.
  std::vector<ScopeId> expression_scopes;
  bool requires_ark_generator = false;
};
// Independently checks syntax ownership, lexical name resolution, declaration
// census and provenance shape. The caller owns the immutable input.
// TDZ/initialization, effects, CFG edges and ABI facts need semantic validation.
[[nodiscard]] std::variant<TreeStructure, TreeStructureError>
VerifyTreeStructure(const FunctionTree& tree,
                    analysis::SemanticBudget budget = {}, const GlobalScope* destination = nullptr, TreeCensusFailure* census = nullptr);
// Module completion can use native fallthrough only where it does not resume
// work a return would have skipped or retain a pending abrupt completion.
[[nodiscard]] std::variant<TreeStructure, TreeStructureError>
VerifyModuleTreeStructure(const FunctionTree& tree,
                          analysis::SemanticBudget budget, const GlobalScope* destination);
// Conditional syntax only. Ordinary verification/printing rejects this class
// draft until actual creator enclosure and recovery ports have been checked.
[[nodiscard]] std::variant<TreeStructure, TreeStructureError>
VerifyClassInitializerStructure(const FunctionTree&,
                                analysis::SemanticBudget = {});
}  // namespace abcd::source
#endif
