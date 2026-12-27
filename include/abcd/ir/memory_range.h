// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <limits>
#include <optional>

#include "abcd/ir/memory_sequence.h"

namespace abcd::ir {
// Byte offsets relative to one proven origin. Never compare offsets
// across origins or treat an unrepresentable interval as disjoint.
struct MemoryRange {
  using Offset = std::int64_t;
  Offset begin, end;

  constexpr bool Contains(MemoryRange part) const {
    return begin <= part.begin && part.begin < part.end && part.end <= end;
  }
  static constexpr std::optional<Offset> Shift(Offset base, Offset delta) {
    using Bounds = std::numeric_limits<Offset>;
    if ((delta < 0 && base < Bounds::min() - delta) ||
        (delta > 0 && base > Bounds::max() - delta))
      return {};
    return base + delta;
  }
  static constexpr std::optional<MemoryRange> Project(Offset start,
                                                      MemorySequence sequence) {
    const auto width = sequence.Bytes();
    if (!width) return {};
    const auto end = Shift(start, width);
    if (!end) return {};
    return MemoryRange{start, *end};
  }
  constexpr std::optional<MemoryRange> Translated(Offset displacement) const {
    if (begin >= end) return {};
    const auto first = Shift(begin, displacement);
    const auto last = Shift(end, displacement);
    if (!first || !last) return {};
    return MemoryRange{*first, *last};
  }
};
}  // namespace abcd::ir
