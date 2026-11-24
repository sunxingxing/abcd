#ifndef ABCD_SOURCE_FOR_OF_EVALUATION_H_
#define ABCD_SOURCE_FOR_OF_EVALUATION_H_
#include "evaluation_plan.h"
namespace abcd::source {
EvaluationFailure ForOfEvaluationFailure(const analysis::ValueProgram&,ForOfIterationFailure,const CompletionPorts* = nullptr);
std::optional<EvaluationFailure> BuildForOfEvaluation(const analysis::ValueProgram&,
    const ForOfEvaluationInput&, EvaluationPlan&, analysis::SemanticBudget&,
    std::shared_ptr<const ForOfEvaluationPlan>* reuse);
std::variant<std::uint64_t,EvaluationFailure> VerifyForOfEvaluation(const analysis::ValueProgram&,
    const ForOfEvaluationInput*,const EvaluationPlan&,analysis::SemanticBudget);
inline bool HasExplicitForOfPayload(analysis::PendingCompletionKind kind, bool exception_edge, bool inside_close) {
  using Kind = analysis::PendingCompletionKind;
  return !exception_edge && !inside_close && (kind == Kind::kReturn || kind == Kind::kThrow);
}
inline bool ForOfOperation(const EvaluationPlan& p,analysis::OpId id) {
  return p.for_of && id.value<p.for_of->operations.size() && p.for_of->operations[id.value].has_value();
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
