// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FOR_OF_DERIVATION_H_
#define ABCD_SOURCE_FOR_OF_DERIVATION_H_

#include "for_of_evaluation_plan.h"

namespace abcd::source {
// One synchronous derivation, borrowing the exact input and its freshly
// checked iterator identities. Only the combined builder can construct it.
// Standalone consumers of supplied evidence verify their inputs independently.
class ForOfEvaluationProofs {
 private:
  friend std::variant<ForOfEvaluationPlan, ForOfIterationFailure> BuildForOfEvaluationPlan(
      const analysis::ValueProgram&, const ForOfEvaluationInput&, analysis::SemanticBudget);
  ForOfEvaluationProofs(const analysis::ValueProgram& graph, const ForOfEvaluationInput& input,
      const ForOfIdentityIndex& identity) : graph_(graph), input_(input), identity_(identity) {}
  std::variant<ForOfIterationProof, ForOfIterationFailure> ProveIterations(analysis::SemanticBudget) const;
  std::variant<std::uint64_t, ForOfIterationFailure> VerifyIterations(
      const ForOfIterationProof&, analysis::SemanticBudget) const;
  std::variant<ForOfEvents, ForOfIterationFailure> BuildEvents(
      const ForOfIterationProof&, analysis::SemanticBudget) const;
  const analysis::ValueProgram& graph_;
  const ForOfEvaluationInput& input_;
  const ForOfIdentityIndex& identity_;
};
}  // namespace abcd::source
#endif
