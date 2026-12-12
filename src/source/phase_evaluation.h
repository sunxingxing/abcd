// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PHASE_EVALUATION_H_
#define ABCD_SOURCE_PHASE_EVALUATION_H_

#include "evaluation_plan.h"

namespace abcd::source {
class ClassKeyOperands;
struct PhaseEvaluationCost {
  std::size_t bytes = 0;
  std::uint64_t work = 0;
};
// Requires fresh availability, aliases, LiteralPlan and exceptional copy validation.
// Discard the candidate plan on failure; original phases/SSA are never edited.
[[nodiscard]] std::variant<PhaseEvaluationCost, EvaluationFailure> BuildPhaseExpressions(
    const analysis::ValueProgram& graph, EvaluationPlan& plan, analysis::SemanticBudget budget,
    const ClassKeyOperands& class_keys,
    std::span<const analysis::OpId> lexical_receiver_checks = {});
// Checks proposed forest edges and ordered interval equations independently;
// does not rerun the builder's choice of which operands to retain as snapshots.
[[nodiscard]] std::variant<PhaseEvaluationCost, EvaluationFailure> VerifyPhaseExpressions(
    const analysis::ValueProgram& graph, const EvaluationPlan& plan, analysis::SemanticBudget budget);
// Given checked selection operands, replay fields, compositions and corridors.
[[nodiscard]] std::variant<PhaseEvaluationCost, EvaluationFailure> VerifyPhaseExpressionForest(
    const analysis::ValueProgram& graph, const EvaluationPlan& plan, analysis::SemanticBudget budget);
// The full evaluator has checked the fields and emission for this graph and
// placement. A pending placement borrows its replacement emission here.
class CheckedPhaseProjection {
 public:
  const ExceptionCopyEmission& Emission() const { return emission_; }
 private:
  friend std::variant<std::uint64_t, EvaluationFailure> VerifyEvaluationForFlow(
      const analysis::ValueProgram&, const EvaluationPlan&, analysis::SemanticBudget,
      EvaluationFlow, const ForOfEvaluationInput*, const analysis::ExceptionRegions*, ExceptionCopyEmission*);
  explicit CheckedPhaseProjection(const ExceptionCopyEmission& emission) : emission_(emission) {}
  const ExceptionCopyEmission& emission_;
};
[[nodiscard]] std::variant<PhaseEvaluationCost, EvaluationFailure> VerifyPhaseExpressionForest(
    const analysis::ValueProgram& graph, const EvaluationPlan& plan, analysis::SemanticBudget budget,
    CheckedPhaseProjection, const ClassKeyOperands&);
// Source occurrence projection on an already validated graph and alias map.
// A caller supplying copy_steps requests pure-copy identity and charges its walk.
[[nodiscard]] bool IsMemberReceiver(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, const analysis::OperandUse& use,
    std::uint64_t* copy_steps = nullptr);
// Only after fresh evaluation verification; lookup, not a certificate. Includes
// the same owned cross-phase references in freshly checked literal nesting,
// and normal-flow closed pure values with independently checked single uses.
[[nodiscard]] bool CrossEvaluationInline(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::OpId producer);
}  // namespace abcd::source
#endif
