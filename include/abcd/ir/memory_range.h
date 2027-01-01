// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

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
  // Integer translations d for which [part.begin+d, part.end+d) intersects
  // this interval. An unrepresentable endpoint is not a disjointness proof.
  constexpr std::optional<MemoryRange> OverlappingBases(MemoryRange part) const {
    if (begin >= end || part.begin >= part.end) return {};
    const auto subtract = [](Offset a, Offset b) -> std::optional<Offset> {
      using Bounds = std::numeric_limits<Offset>;
      if ((b > 0 && a < Bounds::min() + b) || (b < 0 && a > Bounds::max() + b)) return {};
      return a - b;
    };
    const auto first = subtract(begin, part.end - 1);
    const auto last = subtract(end, part.begin);
    if (!first || !last) return {};
    return MemoryRange{*first, *last};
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
    return Translated(displacement, displacement);
  }
  // Envelope over inclusive displacement bounds. Gaps are possible,
  // so this does not establish that any particular byte was written.
  constexpr std::optional<MemoryRange> Translated(Offset minimum, Offset maximum) const {
    if (begin >= end || minimum > maximum) return {};
    const auto first = Shift(begin, minimum);
    const auto last = Shift(end, maximum);
    if (!first || !last) return {};
    return MemoryRange{*first, *last};
  }
};

// Union within a single origin. Preserve holes, including one-byte gaps.
// The caller owns the distinction between possible and definite writes.
inline void IncludeRange(std::vector<MemoryRange>& rows, MemoryRange range) {
  if (range.begin >= range.end) return;
  if (rows.empty() || rows.back().end < range.begin) {
    rows.push_back(range);
    return;
  }
  auto first = std::lower_bound(rows.begin(), rows.end(), range.begin,
      [](MemoryRange row, auto start) { return row.end < start; });
  if (first->begin > range.end) {
    rows.insert(first, range);
    return;
  }
  first->begin = std::min(first->begin, range.begin);
  first->end = std::max(first->end, range.end);
  auto last = first + 1;
  while (last != rows.end() && last->begin <= first->end) {
    first->end = std::max(first->end, last->end);
    ++last;
  }
  rows.erase(first + 1, last);
}
}  // namespace abcd::ir
