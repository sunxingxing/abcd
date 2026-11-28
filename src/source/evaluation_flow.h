#ifndef ABCD_SOURCE_EVALUATION_FLOW_H_
#define ABCD_SOURCE_EVALUATION_FLOW_H_

#include <utility>

#include "evaluation_plan.h"
#include "../analysis/phased_availability_scope.h"

namespace abcd::source {
// Only the normal planner can publish a checked plan. The family holds it
// immutable through tree construction and the subsequent tree checks.
class CheckedNormalEvaluation {
 public:
  template<class... Args>
  static std::variant<CheckedNormalEvaluation, EvaluationFailure> Build(
      const analysis::ValueProgram& graph, Args&&... args) {
    auto built = BuildEvaluationPlan(graph, std::forward<Args>(args)...);
    if (const auto* error = std::get_if<EvaluationFailure>(&built)) return *error;
    return CheckedNormalEvaluation(graph, std::get<EvaluationPlan>(std::move(built)));
  }

  CheckedNormalEvaluation(CheckedNormalEvaluation&& other)
      : graph_(std::exchange(other.graph_, nullptr)), plan_(std::move(other.plan_)) {}
  const EvaluationPlan& Plan() const { return plan_; }

 private:
  friend class ScopedNormalEvaluation;
  CheckedNormalEvaluation(const analysis::ValueProgram& graph, EvaluationPlan&& plan)
      : graph_(&graph), plan_(std::move(plan)) {}

  const analysis::ValueProgram* graph_;
  EvaluationPlan plan_;
};

class ScopedNormalEvaluation {
 public:
  explicit ScopedNormalEvaluation(const CheckedNormalEvaluation& checked)
      : checked_(checked), previous_(active_) { active_ = this; }
  ScopedNormalEvaluation(CheckedNormalEvaluation&&) = delete;
  ~ScopedNormalEvaluation() { active_ = previous_; }
  ScopedNormalEvaluation(const ScopedNormalEvaluation&) = delete;
  ScopedNormalEvaluation& operator=(const ScopedNormalEvaluation&) = delete;

  static bool Matches(const analysis::ValueProgram& graph, const EvaluationPlan& plan) {
    return active_ && active_->checked_.graph_ == &graph && &active_->checked_.Plan() == &plan &&
        plan.revision == graph.revision && plan.cfg_revision == graph.cfg_revision;
  }

 private:
  inline static thread_local const ScopedNormalEvaluation* active_ = nullptr;
  const CheckedNormalEvaluation& checked_;
  const ScopedNormalEvaluation* previous_;
};

// The phased availability proof includes the use lists. A normal evaluation
// stops at the use lists here and proves ordering for each proposal separately.
inline std::variant<std::uint64_t, EvaluationFailure> CheckEvaluationFlow(
    const analysis::ValueProgram& graph, EvaluationFlow flow, analysis::SemanticBudget budget,
    analysis::DominatorTree* dominators = nullptr) {
  switch (flow) {
    case EvaluationFlow::kNormal: {
      if (!graph.phases.empty()) return EvaluationError::kUnsupportedOperation;
      if (graph.uses.size() > budget.bytes) return EvaluationError::kResourceLimit;
      auto remaining = budget.work;
      for (const auto count : {graph.values.size(), graph.ops.size(), graph.uses.size(),
                               graph.uses.size(), graph.uses.size()}) {
        if (count > remaining) return EvaluationError::kWorkLimit;
        remaining -= count;
      }
      if (const auto error = analysis::VerifyValueUses(graph, budget.bytes))
        return *error == analysis::ValueGraphError::kResourceLimit
            ? EvaluationError::kResourceLimit : EvaluationError::kInvalidGraph;
      return budget.work - remaining;
    }
    case EvaluationFlow::kPhased: {
      if (graph.phases.empty()) return EvaluationError::kUnsupportedOperation;
      if (!dominators && analysis::PhasedAvailabilityScope::Verified(graph)) {
        if (!budget.work) return EvaluationError::kWorkLimit;
        return std::uint64_t{1};
      }
      auto checked = analysis::VerifyPhasedValueFlow(graph, budget);
      if (auto* proof = std::get_if<analysis::PhasedValueFlowProof>(&checked)) {
        if (dominators) *dominators = std::move(proof->dominators);
        return proof->work;
      }
      const auto error = std::get<analysis::ValueAvailabilityError>(checked);
      if (error == analysis::ValueAvailabilityError::kResourceLimit) return EvaluationError::kResourceLimit;
      if (error == analysis::ValueAvailabilityError::kWorkLimit) return EvaluationError::kWorkLimit;
      return EvaluationError::kUnavailableValue;
    }
  }
  return EvaluationError::kUnsupportedOperation;
}
// Explicit entry points share planning/verification, but never turn a phased
// graph into a normal graph by dropping its phase or exception information.
std::variant<std::uint64_t, EvaluationFailure> VerifyEvaluationForFlow(
    const analysis::ValueProgram& graph, const EvaluationPlan& plan,
    analysis::SemanticBudget budget, EvaluationFlow flow, const ForOfEvaluationInput* for_of = nullptr,
    const analysis::ExceptionRegions* exception_regions = nullptr);
}  // namespace abcd::source
#endif
