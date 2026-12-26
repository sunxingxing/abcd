// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

namespace abcd::native {
// Each step is relative to its parent. Only the combined byte offset is
// applied to the actual operand. No host pointer, dereference or bounds
// assertion is implied by this observed path.
template <std::uint64_t First, std::uint64_t... Rest>
struct GuestSubobject {
  static constexpr std::uint64_t displacement = [] {
    constexpr std::uint64_t steps[]{First, Rest...};
    std::uint64_t offset = 0;
    for (auto step : steps) offset += step;
    return offset;
  }();

  const std::uint64_t address;
  explicit constexpr GuestSubobject(std::uint64_t origin) noexcept
      : address(origin + displacement) {}
};
}  // namespace abcd::native
