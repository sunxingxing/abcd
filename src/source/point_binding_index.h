// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_POINT_BINDING_INDEX_H_
#define ABCD_SOURCE_POINT_BINDING_INDEX_H_

#include "flow_liveness.h"
#include "recovery_scratch.h"
#include <functional>

namespace abcd::source {
// A borrowed index over one unchanged, point-ordered fact table. Validate
// ordering once, then restrict each lookup to the requested point's row.
template <class Facts, class Key>
class PointBindingIndex {
 public:
  PointBindingIndex(Facts facts, std::size_t points,
                    std::size_t bindings, Key key,
                    std::pmr::memory_resource* memory = std::pmr::new_delete_resource())
      : facts_(facts), key_(key), offsets_(memory) {
    if (facts.empty()) return;
    RequireTree(facts.size() <= UINT32_MAX && points < SIZE_MAX,
                TreeStructureError::kResourceLimit);
    // Facts are point-ordered. A new point fixes the start of its row
    // and every intervening empty row. No histogram or prefix pass.
    offsets_.reserve(points + 1);
    std::optional<LiveBinding> previous;
    for (std::size_t i = 0; i < facts.size(); ++i) {
      const LiveBinding fact = key_(facts[i]);
      RequireTree(fact.point.value < points && fact.binding.value < bindings &&
                      (!previous || *previous < fact),
                  TreeStructureError::kOwnership);
      if (fact.point.value >= offsets_.size())
        offsets_.resize(static_cast<std::size_t>(fact.point.value) + 1, static_cast<std::uint32_t>(i));
      previous = fact;
    }
    offsets_.push_back(static_cast<std::uint32_t>(facts.size()));
  }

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
  Facts facts_;
  Key key_;

  std::pmr::vector<std::uint32_t> offsets_;
};
}  // namespace abcd::source

#endif
