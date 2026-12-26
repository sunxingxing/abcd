// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <cstddef>
#include <limits>
#include <span>

namespace abcd::graph {
// Extremes suffice to prove that every explicit entry originates inside
// a contiguous interval. An empty set satisfies every ownership check.
struct EntryBounds {
  static constexpr auto empty = std::numeric_limits<std::size_t>::max();
  std::size_t first = empty, last = 0;
  void Include(EntryBounds other) {
    first = std::min(first, other.first);
    last = std::max(last, other.last);
  }
  bool Inside(std::size_t begin, std::size_t end) const {
    return first == empty || (first >= begin && last < end);
  }
};

// [first, split) is the decision and its fallthrough arm. If split < end,
// the last instruction of that arm is a delimiter and [split, end) is the
// alternative. The owner separately proves the decision's edge to split.
struct OrderedGuard {
  std::size_t first, split, end;
  EntryBounds interior{};
};

// Recheck nested or disjoint candidates in closing order on a new projection.
// Every child lies within one arm of its parent. Reuse the consumed prefix
// as a stack of completed subtrees, even for rejected children. Each site
// contributes once, and a child header is counted only in its parent.
// The projection must stay fixed for the duration of the traversal.
template <class Sources, class Visit>
void RecheckOrderedGuards(std::span<OrderedGuard> guards, Sources sources, Visit visit) {
  std::size_t count = 0;
  auto interior = [&](std::size_t begin, std::size_t end) {
    EntryBounds entries;
    while (end > begin + 1) {
      if (count && guards[count - 1].end == end) {
        const auto& child = guards[--count];
        entries.Include(child.interior);
        end = child.first + 1;
      } else {
        entries.Include(sources(--end));
      }
    }
    return entries;
  };
  for (auto guard : guards) {
    const bool paired = guard.split < guard.end;
    auto right = paired ? interior(guard.split, guard.end) : EntryBounds{};
    auto left = interior(guard.first, guard.split);
    const auto left_stop = paired ? guard.split - 1 : guard.split;
    visit(guard, left.Inside(guard.first, left_stop),
          right.Inside(guard.split, guard.end));
    guard.interior = left;
    if (paired) {
      guard.interior.Include(right);
      guard.interior.Include(sources(guard.split));
    }
    guards[count++] = guard;
  }
}
}  // namespace abcd::graph
