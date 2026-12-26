// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <stdexcept>
#include <vector>

#include "abcd/ir/phi_row.h"

namespace abcd::graph {
// Enumerate a single validated projection in dense edge order. Synthetic
// entries precede real predecessors; parallel edges each get a distinct slot.
class PhiIncoming {
 public:
  void Reset(std::size_t blocks, std::size_t edges) {
    if (edges > UINT32_MAX) throw std::length_error("phi edge overflow");
    counts_.assign(blocks, 0);
    ordinal_.clear();
    ordinal_.reserve(edges);
  }
  bool Empty() const { return counts_.empty(); }
  void AddEdge(std::uint32_t target) {
    ordinal_.push_back(counts_[target]++);
  }
  std::optional<ir::PhiRow> Row(std::uint32_t block, bool entry,
                                std::size_t first, std::size_t total) const {
    if (block >= counts_.size() || (entry && counts_[block] == UINT32_MAX))
      return std::nullopt;
    return ir::PhiRow::At(first, counts_[block] + entry, total);
  }
  // The caller verifies that the edge targets this row's block.
  std::uint32_t Slot(ir::PhiRow row, std::uint32_t edge, bool entry) const {
    return row.first + entry + ordinal_[edge];
  }

 private:
  std::vector<std::uint32_t> counts_, ordinal_;
};
}  // namespace abcd::graph
