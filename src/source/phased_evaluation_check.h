// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PHASED_EVALUATION_CHECK_H_
#define ABCD_SOURCE_PHASED_EVALUATION_CHECK_H_

#include "evaluation_plan.h"

#include <utility>

namespace abcd::source {
class ScopedPhasedEvaluationCheck;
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
    verified_ = nullptr;
    return *this;
  }
  const EvaluationPlan& Plan() const { return plan_; }

 private:
  friend class ScopedPhasedEvaluationCheck;
  CheckedPhasedEvaluation(const analysis::ValueProgram& graph, EvaluationPlan&& plan)
      : graph_(&graph), plan_(std::move(plan)) {}

  const analysis::ValueProgram* graph_;
  EvaluationPlan plan_;
  mutable const ScopedPhasedEvaluationCheck* verified_ = nullptr;
};

class ScopedPhasedEvaluationCheck {
 public:
  // Keep the borrowed descriptor and its analysis owners unchanged until
  // this scope ends. A continuation retry ends the scope before replacing it.
  explicit ScopedPhasedEvaluationCheck(const CheckedPhasedEvaluation& owner,
      const ForOfEvaluationInput* iteration = nullptr)
      : owner_(owner), iteration_(iteration), previous_(active_) { active_ = this; }
  ~ScopedPhasedEvaluationCheck() {
    if (Verified()) owner_.verified_ = nullptr;
    active_ = previous_;
  }
  ScopedPhasedEvaluationCheck(const ScopedPhasedEvaluationCheck&) = delete;
  ScopedPhasedEvaluationCheck& operator=(const ScopedPhasedEvaluationCheck&) = delete;

  static ScopedPhasedEvaluationCheck* Find(const analysis::ValueProgram& graph,
      const EvaluationPlan& plan, const ForOfEvaluationInput* iteration);
  bool Verified() const { return owner_.verified_ == this; }
 private:
  friend std::variant<std::uint64_t, EvaluationFailure> VerifyEvaluationForFlow(
      const analysis::ValueProgram&, const EvaluationPlan&, analysis::SemanticBudget, EvaluationFlow,
      const ForOfEvaluationInput*, const analysis::ExceptionRegions*, ExceptionCopyEmission*);
  void Publish() { owner_.verified_ = this; }
  inline static thread_local ScopedPhasedEvaluationCheck* active_ = nullptr;
  const CheckedPhasedEvaluation& owner_;
  const ForOfEvaluationInput* iteration_;
  ScopedPhasedEvaluationCheck* previous_;
};

}  // namespace abcd::source
#endif
