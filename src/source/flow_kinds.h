// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_KINDS_H_
#define ABCD_SOURCE_FLOW_KINDS_H_
#include "flow_constants.h"
#include "flow_traversal.h"
#include "flow_liveness.h"
#include "flow_value_states.h"
#include "truth_domains.h"
namespace abcd::source {
struct RecoveryExpressionInput;
struct FlowKindScratch;
struct FlowInitializationProgram;
// Detached while an active projection reads it. The method retains one
// pristine workspace between trials. Nested solves own independent rows.
struct EquationOverlay {
  std::vector<FlowValueEquation> rows;
  std::vector<ExprId> changed;
};
class ProjectionEquations {
 public:
  ProjectionEquations(const FunctionTree&, const RecoveryExpressionInput&, FlowKindScratch&);
  ProjectionEquations(const ProjectionEquations&) = delete;
  ProjectionEquations& operator=(const ProjectionEquations&) = delete;
  ~ProjectionEquations();
  const RecoveryExpressionInput& input;
  FlowKindScratch& scratch;
  std::span<const FlowValueEquation> Rows() const;
  // Only method-backed projections keep the sparse rollback ledger.
  std::span<const ExprId> MethodOverrides() const { return changed_; }
  // Only the projection adapter needs an expression schedule. Independent
  // value queries may not supply a postorder at all.
  std::span<const ExprId> Order();
 private:
  // Only edited candidates detach their rows. Nested queries cannot overwrite them.
  std::vector<FlowValueEquation> rows_;
  std::vector<ExprId> changed_;
  EquationOverlay* owner_ = nullptr;
  const FunctionTree& tree_;
  const CanonicalRecoveryOrder* canonical_ = nullptr;
  bool reorder_ = false;
  std::vector<ExprId> rebuilt_;
};
struct FlowNormalKinds {
  std::vector<analysis::ValueKinds> expressions;
  std::vector<TruthDomains> truths;
  std::vector<analysis::ValueKinds> captured_inputs;
  // Present only for the coupled completion solve; indexed by input edges.
  std::vector<std::uint8_t> executable;
  // Exactly the nodes reached from entry by the activated completions.
  std::vector<std::uint8_t> reached;
  std::size_t activated_edges = 0;
  std::vector<std::uint8_t> initialized_reads;
  std::vector<FlowReadCompletion> read_completions;
  std::vector<std::uint8_t> original_effects;
};
// Sparse normal-value equations over this exact projected graph. Successful
// writes and unchanged original evaluation intervals generate domains;
// throwing paths retain the previous state. Static
// definition identity never equates values across executions or scope reentry.
// Optional effect facts enable joint executable-completion/value propagation.
// They belong to this exact graph; the solver owns its changing domain span.
// Without them this remains the independent fixed-graph domain analysis.
// Initialization clauses, truth/nullish predicates and raw-proof invalidation
// share edge activation. Truth widening wakes dependents even if kinds do not.
// Valid raw proofs intersect current domains. Withdrawal restores the join of
// suspended inputs. Values widen and executable edges only activate.
// With initialization equations, an empty input assignment table seeds
// assignment effects from the checked graph's definitions.
[[nodiscard]] std::variant<FlowNormalKinds,TreeStructureError> AnalyzeFlowNormalKinds(
    const FunctionTree&,const RecoveryFlow&,const FlowLiveness&,
    const RecoveryExpressionInput&,
    const FlowEffectInput* completion = nullptr,const FlowInitializationProgram* initialization = nullptr);
[[nodiscard]] std::variant<FlowNormalKinds,TreeStructureError> AnalyzeFlowNormalKinds(
    const FunctionTree&,const RecoveryFlow&,const FlowValueStates&,
    const RecoveryExpressionInput&,
    const FlowEffectInput* completion = nullptr,const FlowInitializationProgram* initialization = nullptr);
// The projection exclusively owns the candidate. Successful joint solving
// publishes captures directly. Borrowed event proofs must be consumed by
// refinement before the next solve or release of the scratch or traversal.
// Their arrays in FlowNormalKinds remain empty.
// Consumes the initialization program. Only its buffer capacity may be
// reused afterwards. Independent queries above never consume their inputs.
// Only BuildCandidate with this method's original graph enumerates
// exactly its indexed operations. External graphs can supply extra rows.
enum class ResultCoverage { kIndependent, kMethodIndex };
[[nodiscard]] std::variant<FlowNormalKinds, TreeStructureError> SolveProjectionDomains(
    const FunctionTree&, RecoveryFlow&, const FlowValueStates&, const FlowEffectInput&,
    FlowInitializationProgram& consumed, const ProjectionEquations&, RecoveryFlow::BindingTransfers&,
    SolvedEventProofs&, ResultCoverage = ResultCoverage::kIndependent, FlowTraversal::Replay* = nullptr);
}  // namespace abcd::source
#endif
