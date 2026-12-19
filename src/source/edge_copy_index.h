// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EDGE_COPY_INDEX_H_
#define ABCD_SOURCE_EDGE_COPY_INDEX_H_

#include <algorithm>
#include <limits>
#include <type_traits>

#include "../phase_arena.h"
#include "edge_copies.h"

namespace abcd::source {
inline void RequireCopy(bool condition, CopyError error) { if (!condition) throw error; }
struct CopyDestination { analysis::ValueId value; std::uint32_t row; };
class CopyIndex {
 public:
  explicit CopyIndex(std::span<const ParallelCopy> copies, PhaseArena& arena) : copies_(copies), items_(&arena) {
    RequireCopy(copies.size() <= std::numeric_limits<std::uint32_t>::max(), CopyError::kResourceLimit);
    items_.reserve(copies.size());
    bool ordered = true;
    for (std::size_t i = 0; i < copies.size(); ++i) {
      const auto value = copies[i].destination;
      if (i && !(items_.back().value < value)) ordered = false;
      items_.push_back({value, static_cast<std::uint32_t>(i)});
    }
    if (ordered) return;  // Strict order already proves uniqueness.
    std::sort(items_.begin(), items_.end(), [&](auto a, auto b) { return a.value < b.value; });
    for (std::size_t i = 1; i < items_.size(); ++i) {
      RequireCopy(items_[i - 1].value != items_[i].value, CopyError::kDuplicateDestination);
    }
  }
  std::optional<std::uint32_t> Find(analysis::ValueId value) const {
    const auto found = std::lower_bound(items_.begin(), items_.end(), value,
        [&](auto item, auto key) { return item.value < key; });
    if (found == items_.end() || found->value != value) return {};
    return found->row;
  }
  // Replay only the immutable parallel assignment that built this index.
  // No scheduler state participates in the independent token simulation.
  void Verify(const EdgeCopies& plan) const;

 private:
  std::span<const ParallelCopy> copies_;
  std::pmr::vector<CopyDestination> items_;
};
inline bool SameCopyValue(const analysis::ValueOperand& a, const analysis::ValueOperand& b) {
  if (a.index() != b.index()) return false;
  return std::visit([&](const auto& value) {
    using T = std::decay_t<decltype(value)>;
    if constexpr (std::is_same_v<T, analysis::SpecialValue>) return value == std::get<T>(b);
    else return value.value == std::get<T>(b).value;
  }, a);
}
}  // namespace abcd::source
#endif
