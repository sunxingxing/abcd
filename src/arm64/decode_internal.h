// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include "abcd/arm64/decode.h"

namespace abcd::arm64 {
inline constexpr unsigned kMemoryMask = 0x0a000000, kMemoryBits = 0x08000000;
inline constexpr unsigned kFloatingMask = 0x0e000000,
                          kFloatingBits = 0x0e000000;
constexpr std::int64_t SignedField(unsigned field, unsigned width) {
  const auto sign = 1u << (width - 1);
  return static_cast<std::int64_t>(field ^ sign) - sign;
}

constexpr std::int64_t Relative(unsigned field, unsigned width) {
  return SignedField(field, width) * 4;
}

native::Decoded DecodeMemoryGroup(std::uint32_t word, std::size_t pc,
                                  Features features);
native::Decoded DecodeFloatingGroup(std::uint32_t word, std::size_t pc,
                                    Features features);
}  // namespace abcd::arm64
