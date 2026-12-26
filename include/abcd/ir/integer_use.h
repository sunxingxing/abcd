// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

namespace abcd::ir {
enum class IntegerInterpretation : std::uint8_t { kNeutral, kSigned, kUnsigned };

// Each width has two independent observations. Neither implies a declared type.
struct IntegerUses {
  constexpr void Observe(unsigned bits, IntegerInterpretation interpretation) {
    uses_ |= Mask(bits, interpretation);
  }
  constexpr bool Has(unsigned bits, IntegerInterpretation interpretation) const {
    return (uses_ & Mask(bits, interpretation)) != 0;
  }
  constexpr bool Empty() const { return uses_ == 0; }
  // Keep complete interpretations only. Narrowing a value cannot turn
  // a wider use into evidence for a narrower operation.
  constexpr IntegerUses LowBits(unsigned bits) const {
    const auto highest = Mask(bits, IntegerInterpretation::kUnsigned);
    if (!highest) return {};
    auto result = *this;
    result.uses_ &= static_cast<std::uint8_t>(2u * highest - 1u);
    return result;
  }
  constexpr IntegerUses LowWord() const { return LowBits(32); }
  constexpr bool Include(IntegerUses other) {
    const auto before = uses_;
    uses_ |= other.uses_;
    return uses_ != before;
  }
  constexpr bool operator==(const IntegerUses&) const = default;

 private:
  static constexpr std::uint8_t Mask(unsigned bits,
                                     IntegerInterpretation interpretation) {
    unsigned shift;
    switch (bits) {
      case 8: shift = 0; break;
      case 16: shift = 2; break;
      case 32: shift = 4; break;
      case 64: shift = 6; break;
      default: return 0;
    }
    switch (interpretation) {
      case IntegerInterpretation::kSigned:
        return static_cast<std::uint8_t>(1u << shift);
      case IntegerInterpretation::kUnsigned:
        return static_cast<std::uint8_t>(2u << shift);
      default: return 0;
    }
  }

  std::uint8_t uses_ = 0;
};
}  // namespace abcd::ir
