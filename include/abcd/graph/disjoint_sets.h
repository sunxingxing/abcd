// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <cstddef>
#include <memory_resource>
#include <numeric>
#include <vector>

namespace abcd::graph {
// Dense components with union by size and path halving. Root identities
// are internal to the current projection and may change after each join.
class DisjointSets {
 public:
  explicit DisjointSets(
      std::size_t size,
      std::pmr::memory_resource* memory = std::pmr::get_default_resource())
      : parent_(size, memory), weight_(size, 1, memory) {
    std::iota(parent_.begin(), parent_.end(), std::size_t{});
  }
  std::size_t Root(std::size_t i) {
    while (i != parent_[i]) {
      parent_[i] = parent_[parent_[i]];
      i = parent_[i];
    }
    return i;
  }
  void Connect(std::size_t i, std::size_t j) {
    i = Root(i);
    j = Root(j);
    if (i == j) return;
    if (weight_[i] < weight_[j]) std::swap(i, j);
    parent_[j] = i;
    weight_[i] += weight_[j];
  }
  std::size_t Size(std::size_t root) const { return weight_[root]; }

 private:
  std::pmr::vector<std::size_t> parent_, weight_;
};
}  // namespace abcd::graph
