// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <bit>
#include <cstdint>

namespace abcd::arm64 {
inline constexpr unsigned kMinScalableVectorBits = 128;
inline constexpr unsigned kMaxScalableVectorBits = 2048;
inline constexpr unsigned kMinScalablePredicateBytes = kMinScalableVectorBits / 64;
inline constexpr unsigned kMaxScalablePredicateBytes = kMaxScalableVectorBits / 64;

// Arm A64 DecodePredCount. The execution context has checked access and
// supplied the current vector length. Patterns 14–28 select no elements.
constexpr std::uint64_t CountScalableElements(unsigned vector_bits,
                                              unsigned element_bits,
                                              unsigned pattern,
                                              std::int32_t multiplier) {
  const auto lanes = vector_bits / element_bits;
  unsigned count = 0;
  if (!pattern) {
    count = std::bit_floor(lanes);
  } else if (pattern <= 13) {
    const auto exact = pattern <= 8 ? pattern : 1u << (pattern - 5);
    if (exact <= lanes) count = exact;
  } else if (pattern == 29) {
    count = lanes - lanes % 4;
  } else if (pattern == 30) {
    count = lanes - lanes % 3;
  } else if (pattern == 31) {
    count = lanes;
  }
  return static_cast<std::uint64_t>(static_cast<std::int64_t>(count) * multiplier);
}
}  // namespace abcd::arm64
