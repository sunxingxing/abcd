#ifndef ABCD_SOURCE_POINT_BINDING_INDEX_H_
#define ABCD_SOURCE_POINT_BINDING_INDEX_H_

#include "flow_liveness.h"
#include "recovery_scratch.h"
#include <functional>

namespace abcd::source {
// A borrowed index over one unchanged, point-ordered fact table. Validate
// ordering once, then restrict each lookup to the requested point's row.
template <class Fact, class Key>
class PointBindingIndex {
 public:
  PointBindingIndex(std::span<const Fact> facts, std::size_t points,
                    std::size_t bindings, Key key, TreeCheckBudget& budget)
      : facts_(facts), key_(key), budget_(budget), memory_(budget), offsets_(&memory_) {
    if (facts.empty()) return;
    RequireTree(facts.size() <= UINT32_MAX && points < SIZE_MAX,
                TreeStructureError::kResourceLimit);
    budget_.Step(points + 1);
    offsets_.resize(points + 1);
    std::optional<LiveBinding> previous;
    for (const auto& entry : facts) {
      budget_.Step();
      const LiveBinding fact = key_(entry);
      RequireTree(fact.point.value < points && fact.binding.value < bindings &&
                      (!previous || *previous < fact),
                  TreeStructureError::kOwnership);
      ++offsets_[static_cast<std::size_t>(fact.point.value) + 1];
      previous = fact;
    }
    for (std::size_t i = 1; i < offsets_.size(); ++i) {
      budget_.Step();
      offsets_[i] += offsets_[i - 1];
    }
  }

  std::optional<std::size_t> Find(LiveBinding fact) const {
    budget_.Step();
    if (offsets_.empty() || fact.point.value >= offsets_.size() - 1) return {};
    std::size_t first = offsets_[fact.point.value];
    std::size_t last = offsets_[static_cast<std::size_t>(fact.point.value) + 1];
    const auto end = last;
    while (first < last) {
      budget_.Step();
      const auto middle = first + (last - first) / 2;
      if (key_(facts_[middle]).binding < fact.binding) first = middle + 1;
      else last = middle;
    }
    if (first == end || key_(facts_[first]).binding != fact.binding) return {};
    return first;
  }

 private:
  std::span<const Fact> facts_;
  Key key_;
  TreeCheckBudget& budget_;
  RecoveryScratch memory_;
  std::pmr::vector<std::uint32_t> offsets_;
};
}  // namespace abcd::source

#endif
