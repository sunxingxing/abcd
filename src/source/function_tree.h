// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FUNCTION_TREE_H_
#define ABCD_SOURCE_FUNCTION_TREE_H_

#include "capture_tree.h"
#include "cell_lifetime.h"
#include "class_self_scope.h"
#include "completion_plan.h"
#include "control_plan.h"
#include "expression_forest.h"
#include "function_syntax.h"
#include "tree_flow.h"
#include "tree_semantics.h"
#include "iterator_continuation.h"

namespace abcd::source {
struct ConstructedFunction {
  FunctionTree tree;
  // Absent only for explicitly partial trees; never fabricate correspondence.
  std::optional<TreeFlow> flow;
};
enum class FunctionTreeError : std::uint8_t {
  kControl, kExpression, kBinding, kName, kOrigin, kOwnership,
  kResourceLimit, kWorkLimit, kStructure, kSemantics, kCapture
};
// A function-tree refusal with a bounded typed obligation/location and the
// actual failed verifier cause. These fields never influence admission.
struct FunctionTreeFailure {
  FunctionTreeError kind;
  std::variant<std::monostate, ExpressionFailure, ControlError, ExceptionControlError, CompletionError,
      TreeFlowError, TreeStructureError, TreeSemanticFailure, EvaluationFailure> cause;
  std::optional<TreeFailureEvidence> tree;
  std::optional<CellScopeEscape> cell_scope_escape;
  std::optional<ForOfPlacementFailure> placement;
  FunctionTreeFailure(FunctionTreeError value) : kind(value) {}  // NOLINT: implicit kind.
  std::optional<abc::EntityOffset> method;
  FunctionTreeFailure(FunctionTreeError value, ExpressionFailure expression,
      std::optional<abc::EntityOffset> target = {}) : kind(value), cause(expression), method(target) {}
  // Reconsider expression placement only after a concrete consumer or
  // order failure. A new draft must independently satisfy all obligations.
  bool RetrySelectionStatements() const {
    if (const auto* expression = std::get_if<ExpressionFailure>(&cause))
      return expression->kind == ExpressionError::kUnavailableValue;
    const auto* semantic = std::get_if<TreeSemanticFailure>(&cause);
    if (semantic && semantic->kind == TreeSemanticError::kOperator) return true;
    const auto* flow = semantic ? std::get_if<TreeFlowError>(&semantic->cause)
                                : std::get_if<TreeFlowError>(&cause);
    return flow && (*flow == TreeFlowError::kSequence || *flow == TreeFlowError::kPlacement ||
                    *flow == TreeFlowError::kStructure);
  }
  bool RetrySavedReceiver() const {
    const auto* expression = std::get_if<ExpressionFailure>(&cause);
    const auto* plan = expression ? std::get_if<CallPlanFailure>(&expression->cause) : nullptr;
    const auto* error = plan ? std::get_if<CallReferenceError>(&plan->cause) : nullptr;
    return error && *error == CallReferenceError::kSavedAcrossEffect;
  }
  bool operator==(FunctionTreeError value) const { return kind == value; }
};
// Builds syntax checked against IR/control/evaluation and resolved constants. Caller establishes
// callable/strictness from creation evidence; construction does not certify those facts or authorize
// publishing.  An incoming creation derives capture aliases from the actual checked parent tree and
// verifies the resulting child relationship. Caller-supplied captures must be empty in this mode. This
// does not close transitive family premises. AllowPartial currently retains closed expression roots
// before an unsupported lowering in one normal straight-line region without cells/phis/children. The
// suffix becomes an explicit gap; malformed inputs remain errors. Other topologies retain complete-only
// behavior, never a guessed linearization.
[[nodiscard]] std::variant<ConstructedFunction, FunctionTreeFailure>
BuildFunctionTree(const analysis::ValueProgram& graph, const ControlPlan& control,
    const EvaluationPlan& evaluation, FunctionSyntax syntax,
    ExpressionConstants constants,
    const IncomingCaptureTree* incoming = nullptr,
    RecoveryMode recovery = RecoveryMode::kCompleteOnly);
struct ClassInitializerTreeInput {
  const ClassSelfInitializationInput& original;
  const ClassSelfInitialization& initialization;
  const ClassSelfScope& scope;
  std::uint32_t family, member;
  NameId name;
};
// Statement/expression construction uses the common builder. This type cannot
// be wrapped as ConstructedFunction: enclosing captures and original-flow
// class-initialization ports remain independent publication obligations.
struct ClassInitializerTreeDraft {
  FunctionTree tree;
  BindingPlan bindings;
  std::vector<std::optional<ExprId>> expressions;
};
std::variant<ClassInitializerTreeDraft, FunctionTreeFailure>
BuildClassInitializerTreeDraft(const analysis::ValueProgram&,
                               const ControlPlan&, const EvaluationPlan&,
                               FunctionSyntax, ExpressionConstants,
                               const ClassInitializerTreeInput&);
}  // namespace abcd::source
#endif
