// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SELECTION_SCOPE_MEET_H_
#define ABCD_SOURCE_SELECTION_SCOPE_MEET_H_
#include "selection_scope.h"
#include <bit>
#include <numeric>
#include <limits>

namespace abcd::source {
// Binary lifting on the checked containment forest: O(S log S) storage/build,
// O(log S) per meet. This proposes an enclosure, never permission to move an
// effect. Disjoint trees and non-selection consumers have no common owner.
class SelectionScopeMeet {
 public:
  SelectionScopeMeet(std::size_t operations, std::span<const SelectionRegion> regions,
      TreeCheckBudget& budget) : tree_(operations, regions, budget), regions_(regions),
      levels_(std::bit_width(regions.size())), budget_(budget) {
    budget.Array(depths_, regions.size());
    RequireTree(!levels_ || regions.size() <= std::numeric_limits<std::size_t>::max() / levels_,
        TreeStructureError::kResourceLimit);
    budget.Array(ancestors_, regions.size() * levels_);
    std::vector<std::size_t> order; budget.Array(order, regions.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](auto a, auto b) {
      budget.Step(); return tree_.intervals[a].begin < tree_.intervals[b].begin;
    });
    for (const auto i : order) {
      budget.Step();
      const auto parent = regions[i].parent;
      const auto ordinal = parent ? tree_.Index().Find(*parent) : std::nullopt;
      if (!ordinal) continue;
      const auto p = *ordinal;
      depths_[i] = depths_[p] + 1; ancestors_[i * levels_] = p;
      for (std::size_t level = 1; level < levels_; ++level) {
        budget.Step(); const auto previous = ancestors_[i * levels_ + level - 1];
        if (previous) ancestors_[i * levels_ + level] = ancestors_[*previous * levels_ + level - 1];
      }
    }
  }
  std::optional<analysis::OpId> Meet(analysis::OpId left, analysis::OpId right) {
    budget_.Step(); if (left == right) return left;
    const auto first = tree_.Index().Find(left), second = tree_.Index().Find(right);
    if (!first || !second) return {};
    std::size_t a = *first, b = *second;
    if (depths_[a] < depths_[b]) std::swap(a, b);
    const auto difference = depths_[a] - depths_[b];
    for (std::size_t level = 0; level < levels_; ++level) {
      budget_.Step(); if ((difference >> level) & 1U) a = *ancestors_[a * levels_ + level];
    }
    if (a == b) return regions_[a].branch;
    for (std::size_t level = levels_; level-- > 0;) {
      budget_.Step(); const auto x = ancestors_[a * levels_ + level], y = ancestors_[b * levels_ + level];
      if (x != y) {
        if (!x || !y) return {};
        a = *x; b = *y;
      }
    }
    const auto parent = ancestors_[a * levels_];
    return parent ? std::optional{regions_[*parent].branch} : std::nullopt;
  }
 private:
  SelectionScopeTree tree_;
  std::span<const SelectionRegion> regions_;
  std::size_t levels_;
  TreeCheckBudget& budget_;
  std::vector<std::size_t> depths_;
  std::vector<std::optional<std::size_t>> ancestors_;
};
}  // namespace abcd::source
#endif
