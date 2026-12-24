// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstdint>

namespace abcd::native {
// Inputs are architectural words, low first, independent of memory byte
// order. Build a separate result so an aliased source stays readable.
template <unsigned Bits, unsigned Element, class Function, class Vector,
          class... Other>
Vector MapLanes(Function apply, const Vector& first, const Other&... other) {
  static_assert(Bits == 64 || Bits == 128);
  static_assert(Element == 8 || Element == 16 || Element == 32 ||
                Element == 64);
  using Word = std::uint64_t;
  constexpr Word mask = ~Word{0} >> (64 - Element);
  Vector result{};
  for (unsigned i = 0; i < Bits / 64; ++i) {
    Word word = 0;
    for (unsigned offset = 0; offset < 64; offset += Element) {
      const auto lane = [&](const auto& input) -> Word {
        return (Word(input[i]) >> offset) & mask;
      };
      word |= (Word(apply(lane(first), lane(other)...)) & mask) << offset;
    }
    result[i] = word;
  }
  return result;
}
}  // namespace abcd::native
