// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_POINT_BINDING_INDEX_H_
#define ABCD_SOURCE_POINT_BINDING_INDEX_H_

#include "flow_liveness.h"
#include "recovery_scratch.h"
#include <functional>

namespace abcd::source {
// Only offsets survive a candidate. A caller must finish consuming the
// borrowed index before binding another fact table to this storage.
class PointBindingOffsets {
 public:
  explicit PointBindingOffsets(std::pmr::memory_resource* memory) : rows_(memory) {}
 private:
  template<class, class> friend class PointBindingIndex;
  std::pmr::vector<std::uint32_t> rows_;
};

// A borrowed index over one unchanged, point-ordered fact table. Validate
// ordering once, then restrict each lookup to the requested point's row.
template <class Facts, class Key>
class PointBindingIndex {
 public:
  PointBindingIndex(Facts facts, std::size_t points,
                    std::size_t bindings, Key key,
                    std::pmr::memory_resource* memory = std::pmr::new_delete_resource())
      : facts_(facts), key_(key), owned_(memory) {
    Bind(points, bindings, owned_);
  }
  PointBindingIndex(Facts facts, std::size_t points, std::size_t bindings, Key key,
                    PointBindingOffsets& storage)
      : facts_(facts), key_(key), owned_(std::pmr::new_delete_resource()) {
    Bind(points, bindings, storage);
  }
  PointBindingIndex(const PointBindingIndex&) = delete;
  PointBindingIndex& operator=(const PointBindingIndex&) = delete;

  std::optional<std::size_t> Find(LiveBinding fact) const {
    if (offsets_.empty() || fact.point.value >= offsets_.size() - 1) return {};
    std::size_t first = offsets_[fact.point.value];
    std::size_t last = offsets_[static_cast<std::size_t>(fact.point.value) + 1];
    if (last == first + 1) {
      if (key_(facts_[first]).binding == fact.binding) return first;
      return {};
    }
    const auto end = last;
    while (first < last) {
      const auto middle = first + (last - first) / 2;
      if (key_(facts_[middle]).binding < fact.binding) first = middle + 1;
      else last = middle;
    }
    if (first == end || key_(facts_[first]).binding != fact.binding) return {};
    return first;
  }

 private:
  void Bind(std::size_t points, std::size_t bindings, PointBindingOffsets& storage) {
    if (facts_.empty()) return;
    RequireTree(facts_.size() <= UINT32_MAX && points < SIZE_MAX,
                TreeStructureError::kResourceLimit);
    auto& rows = storage.rows_;
    if (!rows.capacity()) rows.reserve(points + 1);
    // The stored starts are monotone, including after an interrupted bind.
    // Equal endpoints certify the entire gap of empty points. At the first
    // mismatch truncate before appending, so no stale suffix is published.
    std::size_t next = 0;
    std::optional<LiveBinding> previous;
    for (std::size_t i = 0; i < facts_.size(); ++i) {
      const LiveBinding fact = key_(facts_[i]);
      const auto point = fact.point.value;
      RequireTree(point < points && fact.binding.value < bindings &&
                      (!previous || *previous < fact),
                  TreeStructureError::kOwnership);
      if (point >= next) {
        if (rows.size() > next && (point >= rows.size() || rows[next] != i || rows[point] != i))
          rows.resize(next);
        next = std::size_t{point} + 1;
        if (rows.size() < next) rows.resize(next, static_cast<std::uint32_t>(i));
      }
      previous = fact;
    }
    if (rows.size() != next + 1 || rows[next] != facts_.size()) {
      rows.resize(next);
      rows.push_back(static_cast<std::uint32_t>(facts_.size()));
    }
    offsets_ = rows;
  }
  Facts facts_;
  Key key_;
  PointBindingOffsets owned_;
  std::span<const std::uint32_t> offsets_;
};
}  // namespace abcd::source

#endif
