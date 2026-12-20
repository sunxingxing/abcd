// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EXPRESSION_FOREST_H_
#define ABCD_SOURCE_EXPRESSION_FOREST_H_

#include "class_key_failure.h"
#include "binding_plan.h"
#include "logical_regions.h"
#include "call_plan.h"
#include "expression_constants.h"

namespace abcd::source {
struct ForOfEmissionView;
struct EdgeExpressions {
  analysis::IncomingKey incoming;
  std::uint32_t first;
  std::uint32_t count;
};
struct ThrowExpressions {
  ThrowCopies placement;
  analysis::OpId root;
  std::uint32_t first;
  std::uint32_t count;
};
struct CatchExpressions {
  analysis::WorkBlockId block;
  std::uint32_t first;
  std::uint32_t count;
};
struct ExpressionForest {
  BindingPlan bindings;
  CallPlan calls;
  std::vector<ExprNode> expressions;
  std::vector<DataProperty> properties;
  std::vector<std::optional<PropertyId>> initializers;
  std::vector<ExprId> arguments;
  std::vector<SymbolId> closure_captures;
  std::vector<TreeOrigin> origins;
  std::vector<TreeOriginId> origin_parts;
  // A branch maps to its condition; a return maps to its returned expression.
  // Jumps, environment placements and removed operations have no expression. Statement assembly owns
  // control-operation placements, not this expression-only construction step.
  std::vector<std::optional<ExprId>> operations;
  // A module or deferred-cell store emitted as its binding's declaration:
  // operations holds the stored value and this the declared symbol.
  std::vector<std::optional<SymbolId>> initializations;
  // Both OpId columns are absent until the first placement of that kind.
  [[nodiscard]] std::optional<PropertyId> Initializer(analysis::OpId op) const {
    return initializers.empty() ? std::nullopt : initializers[op.value];
  }
  [[nodiscard]] std::optional<SymbolId> Initialization(analysis::OpId op) const {
    return initializations.empty() ? std::nullopt : initializations[op.value];
  }
  void SetInitializer(analysis::OpId op, PropertyId property) {
    if (initializers.empty()) initializers.resize(operations.size());
    initializers[op.value] = property;
  }
  void SetInitialization(analysis::OpId op, SymbolId symbol) {
    if (initializations.empty()) initializations.resize(operations.size());
    initializations[op.value] = symbol;
  }
  std::vector<std::optional<ExprId>> for_of_exits;
  std::vector<ExprId> close_assignments; // ForOfCloseStages ordinal; transfer writes only.
  // Flat, exclusively owned assignment roots, in each verified copy schedule's
  // order. These are not operation expressions: statement assembly places them
  // on the exact edge (including empty arms), or once at MethodEntry before the
  // original body, after the language's formal-parameter initialization.
  std::vector<ExprId> edge_assignments;
  std::vector<EdgeExpressions> edges;
  std::vector<ExprId> invocation_saves; // Catch state initialized after formals.
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  // Disjoint root ranges: stage at the certified original/prefix port, commit at
  // Catch entry. Neither is an ordinary edge assignment or operation subtree.
  std::vector<ExprId> throw_assignments;
  // Only nonempty writes are published here. Exception and result plans own
  // coverage with no physical write at the throwing operation.
  std::vector<ThrowExpressions> throws;
  std::vector<ExprId> catch_assignments;
  std::vector<CatchExpressions> catches;
  // First omitted operation at a closed expression boundary. The unchanged
  // graph remains authoritative; no fake terminator or residual CFG is made.
  std::optional<analysis::OpId> recovery_stop;
  // Portion of allocated_bytes owned by retired builder worklists and indexes.
  // The forest's syntax and separately returned stage assignments stay charged.
  std::size_t released_bytes = 0;
};
enum class ExpressionError : std::uint8_t {
  kBinding, kOrigin, kConstant, kUnavailableValue, kUnsupportedOperation,
  kOwnership, kResourceLimit, kWorkLimit
};
// An expression refusal with its typed cause. Compares equal to its kind;
// the cause is diagnostic.
struct ExpressionFailure {
  ExpressionError kind;
  std::variant<std::monostate, CallPlanFailure, ClassKeyPlacementFailure> cause;
  ExpressionFailure(ExpressionError value) : kind(value) {}  // NOLINT: implicit kind.
  ExpressionFailure(ExpressionError value, CallPlanFailure plan) : kind(value), cause(plan) {}
  ExpressionFailure(ExpressionError value, ClassKeyPlacementFailure placement)
      : kind(value), cause(placement) {}
  bool operator==(ExpressionError value) const { return kind == value; }
};
// Inputs must have passed import/rewrite verification. Builds each owned tree
// once in dependency order, without recursion or sharing effectful expressions.
// Checked placements retain runtime order; binding identity uses original IDs.
// Output is NOT a frozen/publication-ready tree; scope/control/source proofs
// still have to be checked after statement assembly.
// The actual callable distinguishes the derived VM entry's undefined value
// from ordinary native this. It does not initialize later frame-this reads.
// Module symbols are the caller's conditional alias order. Their local SymbolIds
// append after bindings.symbols; FunctionTree must retain that exact order.
// Optional names enable buffered overwrite folding by actual key spelling;
// without them preserve the original buffer plus ordered definition suffix.
// Logical selections come from FindSelectionExpressions for the same graph and
// plans; final TreeFlow independently checks their actual syntax/edge ownership.
// Optional polarity orients ordinary statement branches; selection-expression
// branches retain their original orientation. Final TreeFlow derives polarity
// independently from actual control-arm ownership and checks omitted-edge copies.
// AllowPartial can return recovery_stop for a supported straight-line prefix;
// its expressions are still exclusively owned by the retained root operations.
[[nodiscard]] std::variant<ExpressionForest, ExpressionFailure>
BuildExpressionForest(const analysis::ValueProgram& graph,
    const EvaluationPlan& evaluation, std::uint32_t parameter_count,
    FunctionOwnerId owner, ExpressionConstants constants, std::span<const ModuleSymbol> modules = {},
    RecoveryMode recovery = RecoveryMode::kCompleteOnly,
    std::span<const std::u16string> names = {}, std::span<const SelectionRegion> logicals = {},
    std::span<const BranchPolarity> polarity = {}, CallableKind callable = CallableKind::kFunction,
    analysis::ArithmeticSemantics arithmetic = analysis::ArithmeticSemantics::kPinnedRuntime,
    ParameterForm parameters = ParameterForm::kFrameFormals, const ForInEmissionView* enumeration = nullptr, const ForOfEvaluationInput* iteration = nullptr, const ForOfEmissionView* iteration_view = nullptr);
[[nodiscard]] std::variant<ExpressionForest, ExpressionFailure>
BuildPhasedExpressionForest(const analysis::ValueProgram& graph,
    const EvaluationPlan& evaluation, std::uint32_t parameter_count,
    FunctionOwnerId owner, ExpressionConstants constants, std::span<const ModuleSymbol> modules = {},
    RecoveryMode recovery = RecoveryMode::kCompleteOnly,
    std::span<const std::u16string> names = {}, std::span<const SelectionRegion> logicals = {},
    std::span<const BranchPolarity> polarity = {}, CallableKind callable = CallableKind::kFunction,
    analysis::ArithmeticSemantics arithmetic = analysis::ArithmeticSemantics::kPinnedRuntime,
    ParameterForm parameters = ParameterForm::kFrameFormals, const ForInEmissionView* enumeration = nullptr, const ForOfEvaluationInput* iteration = nullptr, const ForOfEmissionView* iteration_view = nullptr);
// Internal draft only: normal-save syntax and its physical-node correspondence.
// Final tree construction must consume this correspondence and reprove coverage.
struct ExceptionResultStages;
struct ResultStagedExpressionForest {
  ExpressionForest forest;
  std::vector<ExprId> assignments;
};
[[nodiscard]] std::variant<ResultStagedExpressionForest, ExpressionFailure>
BuildResultStagedExpressionForest(const analysis::ValueProgram& graph,
    const EvaluationPlan& evaluation,
    const ExceptionResultStages& stages, analysis::WorkBlockId entry, std::uint32_t parameter_count,
    FunctionOwnerId owner, ExpressionConstants constants, std::span<const ModuleSymbol> modules = {},
    RecoveryMode recovery = RecoveryMode::kCompleteOnly,
    std::span<const std::u16string> names = {}, std::span<const SelectionRegion> logicals = {},
    std::span<const BranchPolarity> polarity = {}, CallableKind callable = CallableKind::kFunction,
    analysis::ArithmeticSemantics arithmetic = analysis::ArithmeticSemantics::kPinnedRuntime,
    ParameterForm parameters = ParameterForm::kFrameFormals, const ForInEmissionView* enumeration = nullptr, const ForOfEvaluationInput* iteration = nullptr, const ForOfEmissionView* iteration_view = nullptr);
}  // namespace abcd::source
#endif
