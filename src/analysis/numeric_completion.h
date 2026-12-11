// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_NUMERIC_COMPLETION_H_
#define ABCD_ANALYSIS_NUMERIC_COMPLETION_H_

#include "abcd/analysis/register_value_flow.h"

namespace abcd::analysis {
// Pinned numeric fast paths use the Number directly. Modern NEG handles the
// tagged minimum and signed zero without a callback or a runtime allocation.
// Keep the legacy NEG path and Number values that may carry NaN out of this
// proof. The latter can change representation when negated.
inline bool InertNumberOperand(UnaryOperator operation, ValueKinds input) {
  switch (operation) {
    case UnaryOperator::kToNumeric: return input.IsNumber();
    case UnaryOperator::kNegate:
    case UnaryOperator::kIncrement:
    case UnaryOperator::kDecrement: return input.IsNonNaNNumber();
    default: return false;
  }
}

// The unconsumed SSA reads are already available at import and replay. Check
// the original operand occurrence without indexing or walking the graph again.
inline bool HasInertNumberInput(const SemanticInstruction& instruction,
    std::span<const SsaRead> reads, std::span<const ValueKinds> facts, InstructionId site) {
  const auto& effects = instruction.effects;
  if (effects.exceptional != ExceptionalCompletion::kMayThrow ||
      effects.normal != LanguageEffect::kUserCode ||
      effects.before_throw != LanguageEffect::kUserCode) return false;
  const auto* assignment = std::get_if<ScalarAssignment>(&instruction.operation);
  const auto* unary = assignment ? std::get_if<UnaryExpression>(&assignment->expression) : nullptr;
  return unary && !reads.empty() && reads.front().instruction == site && !reads.front().ordinal &&
      (reads.size() == 1 || reads[1].instruction != site) && reads.front().value.value < facts.size() &&
      InertNumberOperand(unary->op, facts[reads.front().value.value]);
}
}  // namespace abcd::analysis
#endif
