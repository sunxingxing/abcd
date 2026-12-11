// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ADMITTED_TREE_ENVIRONMENTS_H_
#define ABCD_SOURCE_ADMITTED_TREE_ENVIRONMENTS_H_

#include "exception_tree.h"
#include "function_tree.h"

namespace abcd::source {
// The family owns an unpublished class creator until all descendant bodies
// are prepared. Its capture-dependent iterator check belongs to that handoff.
enum class InitialIterationCheck : std::uint8_t { kInDraft, kAfterDescendantClasses };
[[nodiscard]] std::variant<TreeStorage, FunctionTreeFailure> CheckInitialIterationRecovery(
    const analysis::ValueProgram&, const EvaluationPlan&, const FunctionTree&, const OriginalFlow&,
    analysis::SemanticBudget);
// A non-null topology is already charged as part of the caller's live
// evaluation. It must be the exact immutable owner used by the evaluation.
// These calls admit only additional bytes. The caller keeps the charge live
// and transfers it if the finished correspondence outlives the evaluation.
[[nodiscard]] std::variant<ConstructedFunction, FunctionTreeFailure> BuildFunctionTree(
    const analysis::ValueProgram&, const ControlPlan&, const EvaluationPlan&, FunctionSyntax,
    ExpressionConstants, analysis::SemanticBudget, const IncomingCaptureTree*, RecoveryMode,
    const analysis::ValueEnvironments* admitted_environments);
[[nodiscard]] std::variant<ExceptionFunctionDraft, FunctionTreeFailure> BuildExceptionFunctionDraft(
    const analysis::ValueProgram&, const ExceptionTreeInput&, const EvaluationPlan&, FunctionSyntax,
    ExpressionConstants, analysis::SemanticBudget, const IncomingCaptureTree*, FunctionSyntax* failed_syntax,
    const analysis::ValueEnvironments* admitted_environments,
    InitialIterationCheck = InitialIterationCheck::kInDraft);
[[nodiscard]] std::variant<TreeSemantics, TreeSemanticError> VerifyTreeSemantics(
    const analysis::ValueProgram&, const ControlPlan&, const EvaluationPlan&, const FunctionTree&,
    ExpressionConstants, analysis::SemanticBudget, TreeSemanticFailure*, TreeControlCheck,
    TreeAssemblyFacts*, const analysis::ValueEnvironments* admitted_environments);
[[nodiscard]] std::variant<TreeSemantics, TreeSemanticError> VerifyExceptionTreeSemantics(
    const analysis::ValueProgram&, const ExceptionTreeInput&, const EvaluationPlan&, const FunctionTree&,
    ExpressionConstants, analysis::SemanticBudget, TreeControlCheck, TreeSemanticFailure*,
    TreeAssemblyFacts*, const analysis::ValueEnvironments* admitted_environments);
}  // namespace abcd::source
#endif  // ABCD_SOURCE_ADMITTED_TREE_ENVIRONMENTS_H_
