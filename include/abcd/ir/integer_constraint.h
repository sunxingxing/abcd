// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <bit>
#include <cstdint>

namespace abcd::ir {
enum class IntegerRelation : std::uint8_t {
  kEqual,
  kNotEqual,
  kGreater,
  kGreaterEqual,
  kLess
};

// One variable, one constant. Demand describes the comparison input on
// both edges. Known bits describe the variable only on the selected edge.
struct IntegerConstraint {
  bool feasible;
  std::uint64_t known, value, demand;

  static constexpr IntegerConstraint Compare(
      unsigned bits, bool is_unsigned, IntegerRelation relation,
      std::uint64_t bound, bool variable_left, bool taken) {
    if (!bits || bits > 64) return {true, 0, 0, UINT64_MAX};
    const auto mask = UINT64_MAX >> (64 - bits);
    bound &= mask;
    if (relation == IntegerRelation::kEqual || relation == IntegerRelation::kNotEqual) {
      if ((relation == IntegerRelation::kEqual) == taken)
        return {true, mask, bound, mask};
      // Excluding one point leaves both values of every bit except at width one.
      if (bits == 1) return {true, mask, bound ^ 1, mask};
      return {true, 0, 0, mask};
    }

    // Flip the sign bit to put signed values in unsigned rank order. Both
    // outcomes are intervals separated by the first rank of the upper one.
    const auto sign = is_unsigned ? 0 : std::uint64_t{1} << (bits - 1);
    const auto rank = bound ^ sign;
    const bool above = (relation != IntegerRelation::kLess) == variable_left;
    const bool upper = above == taken;
    // x > k and k >= x split after k. Detect the end before incrementing
    // so a 64-bit bound at the maximum never wraps into a false interval.
    const bool after = (relation == IntegerRelation::kGreater) == variable_left;
    if (after && rank == mask) return {!upper, 0, 0, 0};
    const auto split = rank + after;
    if (!split) return {upper, 0, 0, 0};
    const auto lo = upper ? split : 0;
    const auto hi = upper ? mask : split - 1;
    const auto varying = std::bit_width(lo ^ hi);
    const auto known = varying == 64 ? 0 : (mask << varying) & mask;
    const auto demand = mask & (UINT64_MAX << std::countr_zero(split));
    return {true, known, (lo ^ sign) & known, demand};
  }
};

// A path adds constraints by conjunction. A merge retains only the bits
// that agree on every feasible path. Reachability belongs to the caller.
struct KnownBits {
  std::uint64_t known = 0, value = 0;

  static constexpr KnownBits Exact(std::uint64_t bits) { return {UINT64_MAX, bits}; }

  constexpr bool Covers(std::uint64_t mask) const { return !(mask & ~known); }

  [[nodiscard]] constexpr bool Assume(const IntegerConstraint& edge) {
    if (!edge.feasible || ((value ^ edge.value) & known & edge.known)) return false;
    value = (value & known) | (edge.value & edge.known);
    known |= edge.known;
    return true;
  }

  // Operands may vary independently. Correlated reads need a separate
  // identity proof before applying identities such as x ^ x == 0.
  constexpr KnownBits Invert() const { return {known, ~value & known}; }

  constexpr KnownBits And(KnownBits other) const {
    const auto both = known & other.known;
    return {both | (known & ~value) | (other.known & ~other.value),
            both & value & other.value};
  }

  constexpr KnownBits Or(KnownBits other) const {
    return Invert().And(other.Invert()).Invert();
  }

  constexpr KnownBits Xor(KnownBits other) const {
    const auto both = known & other.known;
    return {both, both & (value ^ other.value)};
  }

  constexpr void Join(KnownBits other) {
    known &= other.known & ~(value ^ other.value);
    value &= known;
  }
};
}  // namespace abcd::ir
