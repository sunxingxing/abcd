// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FOR_OF_EVALUATION_H_
#define ABCD_SOURCE_FOR_OF_EVALUATION_H_
#include "evaluation_plan.h"
namespace abcd::source {
// Populate retained phi sources after ownership and binding classification,
// before scheduling parallel copies. The graph and plan must be paired.
[[nodiscard]] std::variant<std::uint64_t, ForOfIterationFailure> IndexForOfCopySources(
    const analysis::ValueProgram&, ForOfEvaluationPlan&);
EvaluationFailure ForOfEvaluationFailure(const analysis::ValueProgram&,ForOfIterationFailure,const CompletionPorts* = nullptr);
std::optional<EvaluationFailure> BuildForOfEvaluation(const analysis::ValueProgram&,
    const ForOfEvaluationInput&, EvaluationPlan&,
    std::shared_ptr<const ForOfEvaluationPlan>* reuse);
std::variant<std::uint64_t,EvaluationFailure> VerifyForOfEvaluation(const analysis::ValueProgram&,
    const ForOfEvaluationInput*,const EvaluationPlan&);
inline bool HasExplicitForOfPayload(analysis::PendingCompletionKind kind, bool exception_edge, bool inside_close) {
  using Kind = analysis::PendingCompletionKind;
  return !exception_edge && !inside_close && (kind == Kind::kReturn || kind == Kind::kThrow);
}
inline bool ForOfOperation(const EvaluationPlan& p,analysis::OpId id) {
  return p.for_of && id.value<p.for_of->operations.size() && p.for_of->operations[id.value].has_value();
}
inline bool YieldReturnDispatch(const EvaluationPlan& plan, analysis::OpId operation) {
  return ForOfOperation(plan, operation) &&
      plan.for_of->operations[operation.value]->role == ForOfRole::kYieldReturnDispatch;
}
inline const ForOfYieldReturn* YieldReturnBranch(const EvaluationPlan& plan, analysis::OpId branch) {
  if (!YieldReturnDispatch(plan, branch)) return nullptr;
  const auto& routes = plan.for_of->yield_returns;
  const auto at = std::ranges::lower_bound(routes, branch, {}, &ForOfYieldReturn::branch);
  return at != routes.end() && at->branch == branch ? &*at : nullptr;
}
// Every expression scheduler consumes the same normal resume edge. The
// original RETURN edge and its copies still belong to completion checking.
inline const ForOfYieldReturn* YieldReturnCommit(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::WorkBlockId source) {
  if (!plan.for_of || plan.for_of->yield_returns.empty()) return nullptr;
  const auto& phase = graph.phases[source.value];
  return phase.phase == analysis::ExceptionPhase::kCommit && phase.operation ?
      YieldReturnBranch(plan, *phase.operation) : nullptr;
}
inline bool NativeYieldReturn(const EvaluationPlan& plan, analysis::OpId yield,
    std::optional<IteratorProtocolId> protocol = {}) {
  if (!plan.for_of) return false;
  const auto& routes = plan.for_of->yield_returns;
  const auto at = std::ranges::lower_bound(routes, yield, {}, &ForOfYieldReturn::yield);
  return at != routes.end() && at->yield == yield && (!protocol || at->protocol == *protocol);
}
// The iterator's private transport has no source evaluation. Callers still
// check their normal edges and exceptional staging before spanning it.
bool IsForOfTransport(const analysis::ValueProgram&, const EvaluationPlan&, analysis::OpId);
bool IsForOfProjectedUse(const analysis::ValueProgram&, const EvaluationPlan&, analysis::UseId);
inline bool ForOfValue(const EvaluationPlan& p,analysis::ValueId id) {
  return p.for_of && id.value<p.for_of->values.size() && p.for_of->values[id.value].has_value();
}
}
#endif
