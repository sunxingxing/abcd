// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EVALUATION_FLOW_H_
#define ABCD_SOURCE_EVALUATION_FLOW_H_

#include "evaluation_plan.h"
#include "../analysis/phased_availability_scope.h"
#include "../analysis/value_use_topology.h"

namespace abcd::source {
template<class Step>
bool EvaluationHasLivePhi(const analysis::ValueProgram& graph, const Step& step) {
  if (const auto* topology = analysis::ScopedValueUseTopology::Checked(graph)) {
    step(graph.values.size());
    return topology->has_live_phi;
  }
  bool has_phi = false;
  for (const auto& value : graph.values) {
    step();
    has_phi |= value.life == analysis::ValueLife::kLive &&
        std::holds_alternative<analysis::PhiDefinition>(value.origin);
  }
  return has_phi;
}
struct EvaluationFlowOrder {
  analysis::DominatorTree owned;
  const analysis::DominatorTree* borrowed = nullptr;
  [[nodiscard]] const analysis::DominatorTree* Get() const {
    return borrowed ? borrowed : owned.nodes.empty() ? nullptr : &owned;
  }
  [[nodiscard]] std::size_t Bytes() const {
    return owned.nodes.capacity() * sizeof(analysis::DominatorNode);
  }
};
// The phased availability proof includes the use lists. A normal evaluation
// stops at the use lists here and proves ordering for each proposal separately.
inline std::variant<std::uint64_t, EvaluationFailure> CheckEvaluationFlow(
    const analysis::ValueProgram& graph, EvaluationFlow flow, analysis::SemanticBudget budget,
    EvaluationFlowOrder* order = nullptr) {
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
      if (const auto* dominators = analysis::PhasedAvailabilityScope::Dominators(graph)) {
        if (!budget.work) return EvaluationError::kWorkLimit;
        if (order) order->borrowed = dominators;
        return std::uint64_t{1};
      }
      auto checked = analysis::VerifyPhasedValueFlow(graph, budget);
      if (auto* proof = std::get_if<analysis::PhasedValueFlowProof>(&checked)) {
        if (order) order->owned = std::move(proof->dominators);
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
// A pending result-saved selection receives its replacement exception
// emission only after the full replay succeeds.
std::variant<std::uint64_t, EvaluationFailure> VerifyEvaluationForFlow(
    const analysis::ValueProgram& graph, const EvaluationPlan& plan,
    analysis::SemanticBudget budget, EvaluationFlow flow, const ForOfEvaluationInput* for_of = nullptr,
    const analysis::ExceptionRegions* exception_regions = nullptr,
    ExceptionCopyEmission* pending_emission = nullptr);
}  // namespace abcd::source
#endif
