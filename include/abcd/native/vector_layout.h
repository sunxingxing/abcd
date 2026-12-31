// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstdint>

#include "abcd/ir/memory_sequence.h"

namespace abcd::native {
// Source lanes are numbered in the concatenation of the two operands.
// Shared by the register proof and the executable backend.
struct LanePermutation {
  enum class Order : std::uint8_t { kNone, kZip, kUnzip, kTranspose, kExtract, kReverse };
  Order order = Order::kNone;
  unsigned offset = 0;
  constexpr explicit operator bool() const { return order != Order::kNone; }
  constexpr unsigned operator()(unsigned i, unsigned lanes) const {
    switch (order) {
      case Order::kZip:
        return (i % 2) * lanes + i / 2 + offset * (lanes / 2);
      case Order::kUnzip:
        return 2 * i + offset;
      case Order::kTranspose:
        return (i % 2) * lanes + (i / 2) * 2 + offset;
      case Order::kExtract:
        return i + offset;
      case Order::kReverse:
        return lanes - 1 - i;
      case Order::kNone:
        return i;
    }
    return i;
  }
};

// Both the effect projection and the executable backend use the memory
// element size, even when register lanes are wider.
constexpr ir::MemorySequence PredicatedVectorSequence(unsigned memory_bits) {
  if (!memory_bits || memory_bits % 8) return {};
  return ir::MemorySequence::Predicated(memory_bits / 8);
}

enum class StructureLayout : std::uint8_t {
  kNone,
  kContiguous,
  kInterleaved,
  kLane,
  kReplicate
};
constexpr bool SingleElement(StructureLayout layout) {
  return layout == StructureLayout::kLane ||
         layout == StructureLayout::kReplicate;
}
constexpr ir::MemorySequence StructureSequence(StructureLayout layout,
                                               unsigned bits, unsigned element,
                                               unsigned registers) {
  if (layout == StructureLayout::kNone || !element || element % 8 ||
      !registers || registers > 4 || bits > 128 || bits % element)
    return {};
  return {SingleElement(layout) ? registers : registers * (bits / element),
          element / 8};
}
}  // namespace abcd::native
