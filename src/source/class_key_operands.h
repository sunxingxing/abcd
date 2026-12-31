// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLASS_KEY_OPERANDS_H_
#define ABCD_SOURCE_CLASS_KEY_OPERANDS_H_

#include "class_key_failure.h"
#include "evaluation_plan.h"
#include "tree_checks.h"

namespace abcd::source {
// Require one observable save. Native method keys and general conversions
// are not covered by the captured field-key projection.
[[nodiscard]] bool IsSavedClassKey(const analysis::ValueProgram&, analysis::OpId);

enum class ClassKeyDiagnostics : std::uint8_t { kOmit, kRetain };

constexpr bool CanEmitClassKeyTiming(ClassKeyTiming timing, FamilySourceDestination destination) {
  if (timing == ClassKeyTiming::kSaved) return destination == FamilySourceDestination::kCommonJs;
  return timing == ClassKeyTiming::kPortable ||
      IsModuleFamilyDestination(destination) || destination == FamilySourceDestination::kArkTsScript;
}

// A source operand candidate for each class key, in installation order. The
// expression scheduler still proves the entire preceding effect interval.
class ClassKeyOperands {
 public:
  ClassKeyOperands(const analysis::ValueProgram&, const EvaluationPlan&, ClassKeyDiagnostics = ClassKeyDiagnostics::kOmit);
  std::span<const ClassKeyEvaluation> ForClass(analysis::OpId id) const {
    if (ranges_.empty()) return {};
    const auto range = ranges_[id.value];
    return keys_.subspan(range.first, range.count);
  }
  const ClassKeyEvaluation* Conversion(analysis::OpId id) const {
    return conversions_.empty() ? nullptr : conversions_[id.value];
  }
  bool Definition(analysis::OpId id) const {
    return !placements_.empty() && placements_[id.value].definition;
  }
  ClassKeyTiming Timing(analysis::OpId id, FamilySourceDestination destination) const {
    if (destination == FamilySourceDestination::kCommonJs && !placements_.empty() &&
        placements_[id.value].save_heritage) return ClassKeyTiming::kSaved;
    return !placements_.empty() && placements_[id.value].ark_timing ?
        ClassKeyTiming::kArk : ClassKeyTiming::kPortable;
  }
  const ClassKeyPlacement* Refusal(analysis::OpId, FamilySourceDestination) const;
 private:
  struct Range { std::size_t first = 0, count = 0; };
  std::span<const ClassKeyEvaluation> keys_;
  std::vector<Range> ranges_;
  std::vector<const ClassKeyEvaluation*> conversions_;
  std::vector<ClassKeyPlacement> placements_;
};
}

#endif
