// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <concepts>
#include <cstddef>
#include <limits>
#include <memory_resource>
#include <span>
#include <stdexcept>
#include <vector>

namespace abcd::graph {
// An immutable scheduling projection of validated def-use occurrences.
// Preserve parallel contributions (including their guards). The original
// use/phi table remains authoritative for operand identity and ordering.
enum class OccurrenceOrder { kForward, kReverse };

template <class Target, std::unsigned_integral Offset = std::size_t,
          OccurrenceOrder order = OccurrenceOrder::kForward>
class ValueDependents {
 public:
  template <class Use, class Source, class Project>
  ValueDependents(std::size_t values, std::span<const Use> uses, Source source,
                  Project project, std::pmr::memory_resource& memory)
      : offsets_(&memory), targets_(&memory) {
    if (values >= offsets_.max_size() ||
        uses.size() > std::numeric_limits<Offset>::max())
      throw std::length_error("value dependency index overflow");
    offsets_.resize(values + 1);
    for (const auto& use : uses) {
      const auto id = source(use);
      if (id >= values) throw std::out_of_range("invalid value dependency");
      ++offsets_[id];
    }
    for (std::size_t i = 1; i <= values; ++i) offsets_[i] += offsets_[i - 1];
    // Filling from row ends restores row starts without a second cursor.
    targets_.resize(uses.size());
    const auto insert = [&](const Use& use) {
      targets_[--offsets_[source(use)]] = project(use);
    };
    if constexpr (order == OccurrenceOrder::kForward) {
      for (auto it = uses.rbegin(); it != uses.rend(); ++it) insert(*it);
    } else {
      for (const auto& use : uses) insert(use);
    }
  }

  bool HasUsers(std::size_t id) const {
    return offsets_[id] != offsets_[id + 1];
  }
  std::span<const Target> Users(std::size_t id) const& {
    return std::span<const Target>(targets_).subspan(
        offsets_[id], offsets_[id + 1] - offsets_[id]);
  }
  std::span<const Target> Users(std::size_t) const&& = delete;

 private:
  std::pmr::vector<Offset> offsets_;
  std::pmr::vector<Target> targets_;
};
}  // namespace abcd::graph
