// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <span>
#include <stdexcept>
#include <vector>

#include "abcd/graph/value_flow.h"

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

  std::size_t Size() const { return offsets_.size() - 1; }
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

// Opt in only when a transfer reads all its inputs and merges
// idempotently. Equality includes every guard in the projected use.
// A self edge may change the source during expansion. Never coalesce it
// or move a notification across it. The occurrence table stays intact.
template <std::equality_comparable Target, class Destination, class Visit>
void VisitIdempotentUsers(std::uint32_t source, std::span<const Target> row,
                          Destination destination, Visit visit) {
  const Target* previous = nullptr;
  for (const auto& edge : row) {
    if (previous && edge == *previous && destination(edge) != source) continue;
    previous = &edge;
    visit(edge);
  }
}

// Dense definition facts share scheduling, not transfer semantics. Only
// changed definitions with users need a visit. A leaf still takes every
// contribution. Pass complete rows so guards and self edges stay visible.
template <PropagationOrder order, class Index, class Seeded, class Merge,
          class Expand>
void PropagateDefinitions(const Index& users,
                          std::pmr::vector<std::uint32_t>& pending,
                          std::span<std::uint8_t> marked, Seeded seeded,
                          Merge merge, Expand expand) {
  if (users.Size() > UINT32_MAX || marked.size() != users.Size())
    throw std::invalid_argument("inconsistent definition projection");
  PropagateValues<order>(
      pending,
      [&](std::uint32_t id, const auto& input) {
        return merge(id, input) && users.HasUsers(id);
      },
      [&](const auto& schedule, const auto&) {
        for (std::uint32_t id = 0; id < marked.size(); ++id) {
          marked[id] = 0;
          if (seeded(id) && users.HasUsers(id)) schedule(id);
        }
      },
      [&](std::uint32_t id, const auto& offer) {
        expand(id, users.Users(id), offer);
      },
      [&](std::uint32_t id) -> auto& { return marked[id]; });
}
}  // namespace abcd::graph
