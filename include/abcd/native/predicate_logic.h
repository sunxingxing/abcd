// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <stdexcept>

namespace abcd::native {
// One governing predicate bit per bit of the byte. Select preserves the
// second input outside the mask; the other operations zero inactive bits.
enum class PredicateLogic : std::uint8_t {
  kAnd, kBitClear, kXor, kSelect, kOr, kOrNot, kNor, kNand
};

constexpr std::uint8_t ApplyPredicateLogic(PredicateLogic op, unsigned mask,
                                           unsigned left, unsigned right) {
  unsigned result;
  switch (op) {
    case PredicateLogic::kAnd: result = left & right; break;
    case PredicateLogic::kBitClear: result = left & ~right; break;
    case PredicateLogic::kXor: result = left ^ right; break;
    case PredicateLogic::kSelect: return static_cast<std::uint8_t>((left & mask) | (right & ~mask));
    case PredicateLogic::kOr: result = left | right; break;
    case PredicateLogic::kOrNot: result = left | ~right; break;
    case PredicateLogic::kNor: result = ~(left | right); break;
    case PredicateLogic::kNand: result = ~(left & right); break;
    default: throw std::invalid_argument("invalid predicate logic");
  }
  return static_cast<std::uint8_t>(mask & result);
}
}  // namespace abcd::native
