// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstdint>

#include "abcd/ir/memory_sequence.h"

namespace abcd::native {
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
