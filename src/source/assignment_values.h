// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ASSIGNMENT_VALUES_H_
#define ABCD_SOURCE_ASSIGNMENT_VALUES_H_
#include "evaluation_plan.h"
#include "tree_checks.h"
namespace abcd::source {
struct EvaluationSequence;
// Only the selected occurrence returns the value after its original [[Set]].
// Original SSA and store operations remain unchanged. Order/catch proofs still
// have to consume the complete reference/RHS/write subtree at that occurrence.
std::optional<analysis::OpId> AssignmentProducer(const EvaluationPlan&, analysis::UseId);
std::optional<analysis::OpId> EvaluationProducer(const analysis::ValueProgram&, const EvaluationPlan&, analysis::UseId);
// A deferred first store declares the cell. Only other stores can be
// expressed as assignments inside an enclosing expression.
[[nodiscard]] bool IsLexicalAssignment(const EvaluationPlan&, analysis::OpId);
[[nodiscard]] inline EvaluationKind AssignmentResultKind(const analysis::OperandUse& use) {
  return std::holds_alternative<analysis::ValueId>(use.owner)
      ? EvaluationKind::kPhiInput : EvaluationKind::kInline;
}
void BuildAssignmentValues(const analysis::ValueProgram&, EvaluationPlan&,
    std::span<const std::optional<analysis::OpId>> module_peers, const EvaluationSequence&, TreeCheckBudget&,
    std::span<const std::optional<analysis::UseId>> rejected = {});
void VerifyAssignmentValues(const analysis::ValueProgram&, const EvaluationPlan&,
    std::span<const std::optional<analysis::OpId>> module_peers, TreeCheckBudget&);
}  // namespace abcd::source
#endif
