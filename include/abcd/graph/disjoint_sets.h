// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <concepts>
#include <memory_resource>
#include <numeric>
#include <utility>
#include <vector>

namespace abcd::graph {
// Dense components with union by size and path halving. Root identities
// are internal to the current projection and may change after each join.
template <std::unsigned_integral Index>
  requires (!std::same_as<Index, bool>)
class DisjointSets {
 public:
  explicit DisjointSets(
      Index size,
      std::pmr::memory_resource* memory = std::pmr::get_default_resource())
      : parent_(size, memory), weight_(size, 1, memory) {
    std::iota(parent_.begin(), parent_.end(), Index{});
  }
  Index Root(Index i) {
    while (i != parent_[i]) {
      parent_[i] = parent_[parent_[i]];
      i = parent_[i];
    }
    return i;
  }
  void Connect(Index i, Index j) {
    i = Root(i);
    j = Root(j);
    if (i == j) return;
    if (weight_[i] < weight_[j]) std::swap(i, j);
    // Attaching a singleton cannot leave a stale parent below it.
    has_nested_ |= weight_[j] != 1;
    parent_[j] = i;
    weight_[i] += weight_[j];
  }
  Index Size(Index root) const { return weight_[root]; }

  // After the last join, reuse the parent allocation as a direct lookup
  // table. Path halving alone does not flatten every intermediate node.
  [[nodiscard]] std::pmr::vector<Index> ReleaseRoots() && {
    if (has_nested_) {
      for (Index i = 0; i < parent_.size(); ++i)
        if (parent_[i] != i) parent_[i] = Root(parent_[i]);
    }
    return std::move(parent_);
  }

 private:
  std::pmr::vector<Index> parent_, weight_;
  bool has_nested_ = false;
};
}  // namespace abcd::graph
