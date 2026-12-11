// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_OPERAND_LITERAL_H_
#define ABCD_SOURCE_OPERAND_LITERAL_H_

#include <bit>
#include <limits>

#include "abcd/source/source_tree.h"

namespace abcd::source {
// Special numeric operands are numbers, including in parameter scope where
// spelling either of them as a name could read a shadowing binding.
inline std::optional<TreeLiteral> OperandLiteral(const analysis::ValueOperand& operand) {
  if (const auto* integer = std::get_if<analysis::IntegerLiteral>(&operand))
    return IntegerLiteral{integer->value};
  if (const auto* number = std::get_if<analysis::Float64Bits>(&operand))
    return NumberLiteral{number->value};
  const auto* special = std::get_if<analysis::SpecialValue>(&operand);
  if (!special) return {};
  switch (*special) {
    case analysis::SpecialValue::kUndefined: return UndefinedLiteral{};
    case analysis::SpecialValue::kNull: return NullLiteral{};
    case analysis::SpecialValue::kTrue: return BooleanLiteral{true};
    case analysis::SpecialValue::kFalse: return BooleanLiteral{false};
    case analysis::SpecialValue::kNaN:
      return NumberLiteral{std::bit_cast<std::uint64_t>(std::numeric_limits<double>::quiet_NaN())};
    case analysis::SpecialValue::kInfinity:
      return NumberLiteral{std::bit_cast<std::uint64_t>(std::numeric_limits<double>::infinity())};
  }
  return {};
}
// Pool-backed strings use the same checked TextId as an ordinary ValueString.
inline std::optional<TreeLiteral> PatternDefaultLiteral(
    const analysis::PatternDefault& fallback, std::optional<TextId> text) {
  return std::visit([&](auto value) -> std::optional<TreeLiteral> {
    using T = decltype(value);
    if constexpr (std::is_same_v<T, abc::PoolIndex>)
      return text ? std::optional<TreeLiteral>{*text} : std::nullopt;
    else return OperandLiteral(value);
  }, fallback);
}
}  // namespace abcd::source
#endif  // ABCD_SOURCE_OPERAND_LITERAL_H_
