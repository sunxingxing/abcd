// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstdint>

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
}  // namespace abcd::native
