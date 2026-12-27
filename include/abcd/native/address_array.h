// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

namespace abcd::native {
// An element address in the guest address space. Subscripts do not access
// memory, assert object bounds, or turn guest addresses into host pointers.
// The stride belongs to the guest. Element may be an address, a field,
// or a record of field addresses whose host size is unrelated to Stride.
template <std::uint64_t Stride, class Element = std::uint64_t>
struct AddressArray {
  static_assert(Stride != 0);
  std::uint64_t base;

  constexpr Element operator[](std::uint64_t index) const
      noexcept(noexcept(Element{base + index * Stride})) {
    return Element{base + index * Stride};
  }
};
}  // namespace abcd::native
