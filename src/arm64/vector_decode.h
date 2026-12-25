// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include "abcd/arm64/decode.h"
namespace abcd::arm64 {
inline std::uint64_t ExpandFloatImmediate(unsigned imm, unsigned bits) {
  const unsigned fraction = bits == 64 ? 52 : bits == 16 ? 10 : 23;
  const unsigned bias = bits == 64 ? 1023 : bits == 16 ? 15 : 127;
  const unsigned exponent = bias + ((imm >> 4) & 3) + ((imm & 64) ? 0 : 4) - 3;
  return (std::uint64_t{imm >> 7} << (bits - 1)) |
         (std::uint64_t{exponent} << fraction) |
         (std::uint64_t{imm & 15} << (fraction - 4));
}

native::Decoded DecodeStructure(std::uint32_t word, std::size_t pc,
                               const Features& features);
native::Decoded DecodeVector(std::uint32_t word, std::size_t pc,
                             const Features& features);
}  // namespace abcd::arm64
