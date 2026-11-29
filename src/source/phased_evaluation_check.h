#ifndef ABCD_SOURCE_PHASED_EVALUATION_CHECK_H_
#define ABCD_SOURCE_PHASED_EVALUATION_CHECK_H_

#include "evaluation_plan.h"

#include <utility>

namespace abcd::source {
// A phased plan stays immutable while family consumers use it. The
// builder's contextual verification does not authorize a context-free call.
class CheckedPhasedEvaluation {
 public:
  template<class... Args>
  static std::variant<CheckedPhasedEvaluation, EvaluationFailure> Build(
      const analysis::ValueProgram& graph, Args&&... args) {
    auto built = BuildPhasedEvaluationPlan(graph, std::forward<Args>(args)...);
    if (const auto* error = std::get_if<EvaluationFailure>(&built)) return *error;
    return CheckedPhasedEvaluation(graph, std::get<EvaluationPlan>(std::move(built)));
  }

  CheckedPhasedEvaluation(CheckedPhasedEvaluation&& other)
      : graph_(std::exchange(other.graph_, nullptr)), plan_(std::move(other.plan_)) {}
  CheckedPhasedEvaluation& operator=(CheckedPhasedEvaluation&& other) {
    graph_ = std::exchange(other.graph_, nullptr);
    plan_ = std::move(other.plan_);
    verified_ = false;
    return *this;
  }
  const EvaluationPlan& Plan() const { return plan_; }

 private:
  friend class ScopedPhasedEvaluationCheck;
  CheckedPhasedEvaluation(const analysis::ValueProgram& graph, EvaluationPlan&& plan)
      : graph_(&graph), plan_(std::move(plan)) {}

  const analysis::ValueProgram* graph_;
  EvaluationPlan plan_;
  mutable bool verified_ = false;
};

class ScopedPhasedEvaluationCheck {
 public:
  explicit ScopedPhasedEvaluationCheck(const CheckedPhasedEvaluation& owner)
      : owner_(owner), previous_(active_) { active_ = this; }
  ~ScopedPhasedEvaluationCheck() { active_ = previous_; }
  ScopedPhasedEvaluationCheck(const ScopedPhasedEvaluationCheck&) = delete;
  ScopedPhasedEvaluationCheck& operator=(const ScopedPhasedEvaluationCheck&) = delete;

  static ScopedPhasedEvaluationCheck* Find(const analysis::ValueProgram& graph, const EvaluationPlan& plan) {
    if (active_ && active_->owner_.graph_ == &graph && &active_->owner_.Plan() == &plan &&
        !graph.phases.empty() && plan.revision == graph.revision && plan.cfg_revision == graph.cfg_revision)
      return active_;
    return nullptr;
  }
  bool Verified() const { return owner_.verified_; }
 private:
  friend std::variant<std::uint64_t, EvaluationFailure> VerifyEvaluationForFlow(
      const analysis::ValueProgram&, const EvaluationPlan&, analysis::SemanticBudget, EvaluationFlow,
      const ForOfEvaluationInput*, const analysis::ExceptionRegions*, ExceptionCopyEmission*);
  void Publish() { owner_.verified_ = true; }
  inline static thread_local ScopedPhasedEvaluationCheck* active_ = nullptr;
  const CheckedPhasedEvaluation& owner_;
  ScopedPhasedEvaluationCheck* previous_;
};

}  // namespace abcd::source
#endif
