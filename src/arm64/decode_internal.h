// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include "abcd/arm64/decode.h"

namespace abcd::arm64 {
inline constexpr unsigned kMemoryMask = 0x0a000000, kMemoryBits = 0x08000000;
inline constexpr unsigned kFloatingMask = 0x0e000000,
                          kFloatingBits = 0x0e000000;
// AArch64 ConditionHolds accepts both AL and NV unconditionally.
constexpr bool AlwaysHolds(unsigned condition) {
  return condition == 14 || condition == 15;
}

constexpr std::int64_t SignedField(unsigned field, unsigned width) {
  const auto sign = 1u << (width - 1);
  return static_cast<std::int64_t>(field ^ sign) - sign;
}

constexpr std::int64_t Relative(unsigned field, unsigned width) {
  return SignedField(field, width) * 4;
}

inline void SetIntegerConversion(native::Operation& op, bool from_integer,
                                 bool is_unsigned, unsigned source_bits,
                                 unsigned fractional,
                                 native::Rounding rounding) {
  op.op =
      from_integer ? native::Op::kIntegerToFloat : native::Op::kFloatToInteger;
  op.source_bits = source_bits;
  op.unsigned_integer = is_unsigned;
  op.fractional_bits = fractional;
  op.rounding = from_integer ? native::Rounding::kCurrent : rounding;
  op.signal_inexact = !from_integer;
}

// Scalar and SIMD encodings scatter the same three rounding bits
// differently. Normalize only after extracting them in the owning format.
inline bool SetIntegralRounding(native::Operation& op, unsigned mode) {
  if (mode == 5 || mode > 7) return false;
  op.op = native::Op::kFloatRound;
  op.rounding = mode < 5 ? static_cast<native::Rounding>(mode)
                         : native::Rounding::kCurrent;
  op.signal_inexact = mode == 6;
  return true;
}

inline void SetLimitedRounding(native::Operation& op, bool wide, bool current) {
  op.op = native::Op::kFloatRound;
  op.signed_range_bits = wide ? 64 : 32;
  op.rounding = current ? native::Rounding::kCurrent : native::Rounding::kZero;
  op.signal_inexact = true;
}

native::Decoded DecodeMemoryGroup(std::uint32_t word, std::size_t pc,
                                  Features features);
native::Decoded DecodeFloatingGroup(std::uint32_t word, std::size_t pc,
                                    Features features);
}  // namespace abcd::arm64
