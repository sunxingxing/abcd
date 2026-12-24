// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstdint>

namespace abcd::arm64 {
// Execution contract for scalar binary32/binary64 comparisons in the base
// floating-point environment. No host floating operations or conversions.
// An enabled exception transfers control before NZCV is written.
template <unsigned Bits, class State>
void CompareFloat(State& s, std::uint64_t a, std::uint64_t b,
                  bool signal_all_nans) {
  static_assert(Bits == 32 || Bits == 64);
  constexpr unsigned fraction = Bits == 32 ? 23 : 52;
  constexpr auto sign = std::uint64_t{1} << (Bits - 1);
  constexpr auto magnitude = sign - 1;
  constexpr auto quiet = std::uint64_t{1} << (fraction - 1);
  constexpr auto infinity = magnitude & ~(2 * quiet - 1);
  const auto exception = [&](unsigned bit) {
    if (s.fpcr & (bit << 8)) {
      s.fp_trap(bit);
      return true;
    }
    s.fpsr |= bit;
    return false;
  };
  const auto unpack = [&](std::uint64_t& bits) {
    bits &= sign | magnitude;
    if ((s.fpcr & (1u << 24)) && (bits & magnitude) && !(bits & infinity)) {
      bits &= sign;
      return exception(1u << 7);
    }
    return false;
  };
  if (unpack(a) || unpack(b)) return;
  const bool nan_a = (a & magnitude) > infinity,
             nan_b = (b & magnitude) > infinity;
  const bool unordered = nan_a || nan_b;
  if (unordered &&
      (signal_all_nans || (nan_a && !(a & quiet)) || (nan_b && !(b & quiet))) &&
      exception(1))
    return;
  const bool equal = !unordered && (a == b || !((a | b) & magnitude));
  const bool less = !unordered && !equal &&
                    (((a ^ b) & sign) ? (a & sign) != 0
                     : (a & sign)     ? a > b
                                      : a < b);
  s.n = less;
  s.z = equal;
  s.c = !less;
  s.v = unordered;
}
}  // namespace abcd::arm64
