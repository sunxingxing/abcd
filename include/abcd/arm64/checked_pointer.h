// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

#include "abcd/native/product.h"

namespace abcd::arm64 {
// Effective CPTA and CPTM at the evaluation point. Enabling the instruction
// set does not prove either control bit, even for constant operands.
struct PointerChecks {
  bool addition;
  bool multiplication;
};

constexpr std::uint64_t CheckPointer(std::uint64_t base, std::uint64_t result,
                                     bool overflow, PointerChecks checks) {
  const auto prior = ((base >> 55) ^ (base >> 54)) & 1;
  const bool changed = (base >> 56) != (result >> 56);
  if (!(checks.addition && (changed || prior)) &&
      !(checks.multiplication && overflow))
    return result;
  constexpr auto marker = std::uint64_t{1} << 54;
  const auto prefix = base & ~(marker * 2 - 1);
  return prefix | ((prefix >> 1) & marker ? 0 : marker) | (result & (marker - 1));
}

constexpr std::uint64_t CheckedPointerOffset(std::uint64_t base, std::uint64_t offset,
                                             bool subtract, PointerChecks checks) {
  return CheckPointer(base, subtract ? base - offset : base + offset, false, checks);
}

constexpr std::uint64_t CheckedPointerProduct(std::uint64_t base, std::uint64_t x,
                                              std::uint64_t y, bool subtract,
                                              PointerChecks checks) {
  const auto low = x * y;
  const bool overflow = checks.multiplication &&
                        native::ProductHigh(x, y, true) != (std::uint64_t{0} - (low >> 63));
  return CheckPointer(base, subtract ? base - low : base + low, overflow, checks);
}
}  // namespace abcd::arm64
