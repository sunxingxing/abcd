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

struct DefinedReturnRange { SsaValueId value; std::uint32_t begin, end; };

template <class Budget>
void IndexDefinedReturns(std::vector<DefinedReturnRange>& ranges, Budget& budget) {
  budget.Step(ranges.size() * (1 + std::bit_width(ranges.size())));
  std::sort(ranges.begin(), ranges.end(), [](const auto& a, const auto& b) {
    return std::pair(a.value, a.begin) < std::pair(b.value, b.begin);
  });
  std::size_t used = 0;
  for (const auto item : ranges) {
    budget.Step();
    if (used && ranges[used - 1].value == item.value && item.begin <= ranges[used - 1].end)
      ranges[used - 1].end = std::max(ranges[used - 1].end, item.end);
    else ranges[used++] = item;
  }
  ranges.resize(used);
}

template <class Budget>
bool DefinedReturnAt(std::span<const DefinedReturnRange> ranges, SsaValueId value,
                     std::uint32_t position, Budget& budget) {
  budget.Step(1 + std::bit_width(ranges.size()));
  const auto next = std::upper_bound(ranges.begin(), ranges.end(), std::pair(value, position),
      [](auto key, const auto& range) { return key < std::pair(range.value, range.begin); });
  return next != ranges.begin() && (next - 1)->value == value && position < (next - 1)->end;
}
}  // namespace abcd::analysis
#endif
