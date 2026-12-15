// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_DEFINED_RETURN_H_
#define ABCD_ANALYSIS_DEFINED_RETURN_H_

#include <algorithm>
#include <bit>
#include <vector>

#include "abcd/analysis/register_ssa.h"

namespace abcd::analysis {
// The tested value has one captured SSA identity and the opposite operand
// is exactly undefined. Strict equality produces a Boolean, so the numeric
// JEQZ/JNEZ predicates and the language Boolean predicates agree here.
inline std::optional<bool> DefinedBranchTaken(BinaryOperator comparison, UnaryOperator branch) {
  if (comparison != BinaryOperator::kStrictEqual && comparison != BinaryOperator::kStrictNotEqual) return {};
  const bool unequal = comparison == BinaryOperator::kStrictNotEqual;
  switch (branch) {
    case UnaryOperator::kTrueOrNonzeroNumber: case UnaryOperator::kToBoolean: return unequal;
    case UnaryOperator::kFalseOrZero: case UnaryOperator::kLogicalNot: return !unequal;
    default: return {};
  }
}

// On the unequal edge each operand opposite a proven undefined is
// defined. Both implications hold even when that edge is infeasible.
// Keep both SSA identities so operand order never chooses the proof.
template <class Undefined, class Visit>
void VisitDefinedOperands(SsaValueId left, SsaValueId right, Undefined undefined, Visit visit) {
  if (undefined(left)) visit(right);
  if (left != right && undefined(right)) visit(left);
}

struct DefinedReturnRange { SsaValueId value; std::uint32_t begin, end; };

inline void IndexDefinedReturns(std::vector<DefinedReturnRange>& ranges) {
  std::sort(ranges.begin(), ranges.end(), [](const auto& a, const auto& b) {
    return std::pair(a.value, a.begin) < std::pair(b.value, b.begin);
  });
  std::size_t used = 0;
  for (const auto item : ranges) {
    if (used && ranges[used - 1].value == item.value && item.begin <= ranges[used - 1].end)
      ranges[used - 1].end = std::max(ranges[used - 1].end, item.end);
    else ranges[used++] = item;
  }
  ranges.resize(used);
}

inline bool DefinedReturnAt(std::span<const DefinedReturnRange> ranges, SsaValueId value,
                     std::uint32_t position) {
  const auto next = std::upper_bound(ranges.begin(), ranges.end(), std::pair(value, position),
      [](auto key, const auto& range) { return key < std::pair(range.value, range.begin); });
  return next != ranges.begin() && (next - 1)->value == value && position < (next - 1)->end;
}
}  // namespace abcd::analysis
#endif
