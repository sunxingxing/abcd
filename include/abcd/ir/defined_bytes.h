// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

#include "abcd/ir/memory_range.h"

namespace abcd::ir {
// Must-defined bytes relative to one origin. Keep disjoint, nonadjacent
// intervals, independent of value identity, alignment and byte order.
class DefinedBytes {
 public:
  bool Covers(MemoryRange range) const {
    const auto i = std::upper_bound(
        rows_.begin(), rows_.end(), range.begin,
        [](auto start, MemoryRange row) { return start < row.end; });
    return i != rows_.end() && i->Contains(range);
  }

  void Define(MemoryRange range) {
    if (range.begin >= range.end) return;
    auto first = std::lower_bound(
        rows_.begin(), rows_.end(), range.begin,
        [](MemoryRange row, auto start) { return row.end < start; });
    auto last = first;
    while (last != rows_.end() && last->begin <= range.end) {
      range.begin = std::min(range.begin, last->begin);
      range.end = std::max(range.end, last->end);
      ++last;
    }
    if (first == last) {
      rows_.insert(first, range);
    } else {
      *first = range;
      rows_.erase(first + 1, last);
    }
  }

  bool BeginsBefore(MemoryRange::Offset low) const {
    return !rows_.empty() && rows_.front().begin < low;
  }
  void DropBefore(MemoryRange::Offset low) {
    const auto keep = std::upper_bound(
        rows_.begin(), rows_.end(), low,
        [](auto start, MemoryRange row) { return start < row.end; });
    rows_.erase(rows_.begin(), keep);
    if (BeginsBefore(low)) rows_.front().begin = low;
  }

  // No allocation on an unchanged join. A single incoming row may split
  // into several fragments when only some bytes survive on the other arm.
  std::optional<DefinedBytes> NarrowedBy(const DefinedBytes& incoming) const {
    if (this == &incoming) return std::nullopt;
    DefinedBytes result;
    auto& common = result.rows_;
    auto other = incoming.rows_.begin();
    bool changed = false;
    for (auto here = rows_.begin(); here != rows_.end(); ++here) {
      while (other != incoming.rows_.end() && other->end <= here->begin)
        ++other;
      if (other != incoming.rows_.end() && other->Contains(*here)) {
        if (changed) common.push_back(*here);
        continue;
      }
      if (!changed) {
        common.assign(rows_.begin(), here);
        changed = true;
      }
      while (other != incoming.rows_.end() && other->begin < here->end) {
        common.push_back({std::max(here->begin, other->begin),
                          std::min(here->end, other->end)});
        if (other->end >= here->end) break;
        ++other;
      }
    }
    if (!changed) return std::nullopt;
    return result;
  }

 private:
  std::vector<MemoryRange> rows_;
};
}  // namespace abcd::ir
