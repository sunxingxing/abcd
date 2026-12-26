// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

namespace abcd::native {
// An element address in the guest address space. Subscripts do not access
// memory, assert object bounds, or turn guest addresses into host pointers.
template <std::uint64_t Stride>
struct AddressArray {
  static_assert(Stride != 0);
  std::uint64_t base;

  constexpr std::uint64_t operator[](std::uint64_t index) const noexcept {
    return base + index * Stride;
  }
};
}  // namespace abcd::native
