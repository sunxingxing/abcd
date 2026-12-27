// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

namespace abcd::native {
// The caller forms the argument. Only the callee applies FieldOffset.
// These coordinates never imply an object size or a host dereference.
template <std::int64_t ByteOffset, std::int64_t FieldOffset, unsigned Bits>
struct FieldBase {
  static_assert(Bits == 8 || Bits == 16 || Bits == 32 || Bits == 64);
  static constexpr std::int64_t field_offset = FieldOffset;
  static constexpr unsigned bit_width = Bits;
  const std::uint64_t address;

  explicit constexpr FieldBase(std::uint64_t origin) noexcept
      : address(origin + static_cast<std::uint64_t>(ByteOffset)) {}
};

template <std::int64_t ByteOffset, unsigned Bits>
using ElementField = FieldBase<ByteOffset, 0, Bits>;

// The argument already points at the base. Only its consumer accesses the field.
template <std::int64_t FieldOffset, unsigned Bits>
using PointeeField = FieldBase<0, FieldOffset, Bits>;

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

struct RecordOrigin {
  std::uint64_t address;
};

// A returned aggregate can have named fields before its first element.
// Header is an address view, never a host representation of guest bytes.
// Keep one origin even when a slice is selected from another array.
template <std::uint64_t Stride, class Element, std::uint64_t Displacement = 0,
          class Header = RecordOrigin>
struct RecordArray : Header {
  static_assert(Stride != 0);
  constexpr Element operator[](std::uint64_t index) const
      noexcept(noexcept(AddressArray<Stride, Element>{this->address + Displacement}[index])) {
    return AddressArray<Stride, Element>{this->address + Displacement}[index];
  }
};
}  // namespace abcd::native
