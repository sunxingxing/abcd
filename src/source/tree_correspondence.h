// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_TREE_CORRESPONDENCE_H_
#define ABCD_SOURCE_TREE_CORRESPONDENCE_H_

#include "tree_checks.h"
#include "tree_semantics.h"

namespace abcd::source {
inline void RequireMeaning(bool condition, TreeSemanticError error) {
  if (!condition) throw error;
}
// Match a retained source operand to its exact ABI entry. The caller still
// owns provenance, initialization, and any enclosing control occurrence.
[[nodiscard]] std::optional<TreeSemanticError> CheckTreeEntryOperand(const FunctionTree&,
    const analysis::EntryDefinition&, analysis::ValueKinds, const TreeExpression&);
[[nodiscard]] std::optional<TreeSemanticError> CheckTreeReceiverOperand(FunctionOwnerId,
    const TreeExpression&);
// Match a leaf to the actual independently checked source binding for this
// projected SSA definition. Callers still prove availability at a moved site.
[[nodiscard]] bool MatchesTreeValue(const analysis::ValueProgram&, const FunctionTree&,
    const TreeFlow&, analysis::ValueId, const TreeExpression&);
// Internal stages consume the fresh structural/control checks from the same
// invocation. Never accept cached mutable TreeFlow as a public certificate.
void CheckTreeOperands(const analysis::ValueProgram& graph,
    const EvaluationPlan& evaluation, const FunctionTree& tree,
    const TreeFlow& flow, ExpressionConstants constants, TreeCheckBudget& budget, OriginalFlow& original, const ForOfEvaluationInput* iteration = nullptr);
// The preceding operand check has verified phased defaults, single-pass
// scopes and iterator continuations against these unchanged inputs.
void CheckTreeCorrespondenceOrigins(const analysis::ValueProgram& graph,
    const EvaluationPlan& evaluation, const FunctionTree& tree, const TreeFlow& flow, TreeCheckBudget& budget, const OriginalFlow& original);
}  // namespace abcd::source
#endif
