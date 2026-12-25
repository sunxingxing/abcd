// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

namespace abcd::native {
// Portable 64x64 upper product. Carry from the middle limbs before
// correcting the two sign contributions modulo 2^64.
constexpr std::uint64_t ProductHigh(std::uint64_t a, std::uint64_t b,
                                    bool signed_product) {
  const auto lo_a = a & UINT32_MAX, lo_b = b & UINT32_MAX;
  const auto hi_a = a >> 32, hi_b = b >> 32;
  const auto mid = hi_a * lo_b + ((lo_a * lo_b) >> 32);
  const auto carry = (lo_a * hi_b + (mid & UINT32_MAX)) >> 32;
  auto high = hi_a * hi_b + (mid >> 32) + carry;
  if (signed_product) {
    if (a >> 63) high -= b;
    if (b >> 63) high -= a;
  }
  return high;
}
}  // namespace abcd::native
