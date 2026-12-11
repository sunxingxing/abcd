// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "for_in_evaluation.h"
#include "../analysis/value_edits.h"
namespace abcd::source {
bool IsForInTransport(const analysis::ValueProgram& graph, const EvaluationPlan& plan, analysis::OpId id) {
  // The native loop owns these register observations. Acquisition, advance,
  // and the done branch remain explicit control/effect boundaries.
  return ForInOperation(plan, id) && analysis::CanErasePureOp(graph.ops[id.value]);
}
EvaluationFailure ForInEvaluationFailure(const analysis::ValueProgram& graph, ForInFailure failure) {
  const auto kind = failure.kind == ForInError::kResourceLimit ? EvaluationError::kResourceLimit :
      failure.kind == ForInError::kWorkLimit ? EvaluationError::kWorkLimit : EvaluationError::kUnsupportedOperation;
  EvaluationFailure result{kind}; result.evaluation.for_in = failure;
  if (const auto op = failure.operation ? failure.operation : failure.acquisition)
    result.evaluation.location = OperationLocation(graph, *op);
  result.evaluation.use = failure.use; result.evaluation.value = failure.value;
  return result;
}
std::optional<EvaluationFailure> BuildForInEvaluation(const analysis::ValueProgram& graph,
    EvaluationPlan& plan, analysis::SemanticBudget& left) {
  auto built = ScopedForInPlan::Share(graph, left);
  if (const auto* error = std::get_if<ForInFailure>(&built)) return ForInEvaluationFailure(graph, *error);
  plan.for_in = std::get<std::shared_ptr<const ForInPlan>>(std::move(built));
  left.bytes -= plan.for_in->allocated_bytes; left.work -= plan.for_in->work;
  auto events = BuildForInEvents(graph, *plan.for_in, left);
  if (const auto* error = std::get_if<ForInFailure>(&events)) return ForInEvaluationFailure(graph, *error);
  plan.for_in_events = std::get<ForInEvents>(std::move(events));
  left.bytes -= plan.for_in_events->allocated_bytes; left.work -= plan.for_in_events->work;
  return {};
}
std::variant<std::uint64_t, EvaluationFailure> VerifyForInEvaluation(
    const analysis::ValueProgram& graph, const EvaluationPlan& plan, analysis::SemanticBudget left) {
  bool needed = false;
  for (const auto& op : graph.ops) {
    if (!left.work) return EvaluationError::kWorkLimit;
    --left.work;
    needed |= plan.flow == EvaluationFlow::kPhased && op.life == analysis::ValueLife::kLive && std::holds_alternative<analysis::ValueEnumeration>(op.operation);
  }
  if (needed != static_cast<bool>(plan.for_in) || needed != plan.for_in_events.has_value()) return EvaluationError::kOwnership;
  if (!needed) return std::uint64_t{graph.ops.size()};
  auto checked = VerifyForInEvents(graph, *plan.for_in, *plan.for_in_events, left);
  if (const auto* error = std::get_if<ForInFailure>(&checked)) return ForInEvaluationFailure(graph, *error);
  return graph.ops.size() + std::get<std::uint64_t>(checked);
}
} // namespace abcd::source
