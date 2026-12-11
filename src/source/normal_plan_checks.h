// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_NORMAL_PLAN_CHECKS_H_
#define ABCD_SOURCE_NORMAL_PLAN_CHECKS_H_

#include <utility>

#include "control_plan.h"
#include "evaluation_plan.h"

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
  friend class ScopedNormalPlans;
  CheckedNormalEvaluation(const analysis::ValueProgram& graph, EvaluationPlan&& plan)
      : graph_(&graph), plan_(std::move(plan)) {}

  const analysis::ValueProgram* graph_;
  EvaluationPlan plan_;
};

class CheckedNormalControl {
 public:
  static std::variant<CheckedNormalControl, ControlError, ControlFailure> Build(
      const analysis::ValueProgram& graph, analysis::SemanticBudget budget = {},
      std::span<const ControlScopeDemand> scopes = {}) {
    auto built = BuildControlPlan(graph, budget, scopes);
    if (auto* plan = std::get_if<ControlPlan>(&built))
      return CheckedNormalControl(graph, std::move(*plan), scopes.empty());
    if (auto* failure = std::get_if<ControlFailure>(&built)) return std::move(*failure);
    return std::get<ControlError>(built);
  }

  CheckedNormalControl(CheckedNormalControl&& other)
      : graph_(std::exchange(other.graph_, nullptr)), plan_(std::move(other.plan_)),
        unscoped_(other.unscoped_) {}
  const ControlPlan& Plan() const { return plan_; }

 private:
  friend class ScopedNormalPlans;
  CheckedNormalControl(const analysis::ValueProgram& graph, ControlPlan&& plan, bool unscoped)
      : graph_(&graph), plan_(std::move(plan)), unscoped_(unscoped) {}

  const analysis::ValueProgram* graph_;
  ControlPlan plan_;
  bool unscoped_;
};

// A family member lends only its immutable plans. Independent tree checks
// still prove the syntax's placement and correspondence against these plans.
class ScopedNormalPlans {
 public:
  ScopedNormalPlans(const CheckedNormalEvaluation* evaluation, const CheckedNormalControl* control)
      : evaluation_(evaluation), control_(control), previous_(active_) { active_ = this; }
  ~ScopedNormalPlans() { active_ = previous_; }
  ScopedNormalPlans(const ScopedNormalPlans&) = delete;
  ScopedNormalPlans& operator=(const ScopedNormalPlans&) = delete;

  static bool Matches(const analysis::ValueProgram& graph, const EvaluationPlan& plan) {
    return active_ && Matches(graph, plan, active_->evaluation_);
  }
  static bool Matches(const analysis::ValueProgram& graph, const ControlPlan& plan) {
    return active_ && Matches(graph, plan, active_->control_);
  }
  // Selection discovery requests the graph's ordinary control layout.
  // Deferred capture scopes can change that layout and need their own plan.
  static const ControlPlan* SelectionControl(const analysis::ValueProgram& graph) {
    if (!active_ || !active_->control_ || !active_->control_->unscoped_) return nullptr;
    const auto& plan = active_->control_->Plan();
    return Matches(graph, plan, active_->control_) ? &plan : nullptr;
  }

 private:
  template <class Plan, class Checked>
  static bool Matches(const analysis::ValueProgram& graph, const Plan& plan, const Checked* checked) {
    return checked && checked->graph_ == &graph && &checked->Plan() == &plan && graph.phases.empty() &&
        plan.revision == graph.revision && plan.cfg_revision == graph.cfg_revision;
  }

  inline static thread_local const ScopedNormalPlans* active_ = nullptr;
  const CheckedNormalEvaluation* evaluation_;
  const CheckedNormalControl* control_;
  const ScopedNormalPlans* previous_;
};

}  // namespace abcd::source
#endif
