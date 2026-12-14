// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_REFERENCE_SCHEDULE_H_
#define ABCD_SOURCE_REFERENCE_SCHEDULE_H_

#include <array>
#include <span>
#include <vector>

#include "abcd/analysis/value_ir.h"

namespace abcd::source {
struct ReferencePrerequisite {
  analysis::OpId enclosing, nested;
};

// The caller supplies original reference prerequisites, including separately
// owned prefixes. Scheduling grants no fusion or substitution: every attempted
// Reference still checks its exact argument interval before publication.
template <typename Enumerate>
std::vector<analysis::OpId> OrderReferenceCandidates(std::size_t count,
    std::span<const std::uint8_t> enclosing, bool has_prerequisites, Enumerate each_prerequisite) {
  using analysis::OpId;
  std::vector<OpId> order;
  order.reserve(count);
  const auto preferred = [&](std::size_t i) { return !enclosing.empty() && enclosing[i]; };
  if (!has_prerequisites) {
    for (const bool containing : {true, false}) {
      if (containing && enclosing.empty()) continue;
      for (std::uint32_t i = 0; i < count; ++i)
        if (preferred(i) == containing) order.push_back({i});
    }
    return order;
  }

  std::vector<std::size_t> incoming(count), offsets(count + 1), next(count);
  each_prerequisite([&](ReferencePrerequisite edge) {
    ++incoming[edge.enclosing.value];
    ++offsets[edge.nested.value + 1];
  });
  for (std::size_t i = 0; i < count; ++i) {
    next[i] = offsets[i];
    offsets[i + 1] += offsets[i];
  }
  std::vector<OpId> dependents(offsets.back());
  each_prerequisite([&](ReferencePrerequisite edge) {
    dependents[next[edge.nested.value]++] = edge.enclosing;
  });

  // Only ready references participate in the enclosing-first preference.
  // Reuse adjacency cursors for the two FIFO queues. O(operations + edges).
  std::array heads{count, count}, tails{count, count};
  const auto enqueue = [&](std::size_t i) {
    const auto lane = preferred(i) ? 0 : 1;
    next[i] = count;
    if (tails[lane] == count) heads[lane] = i;
    else next[tails[lane]] = i;
    tails[lane] = i;
  };
  for (std::size_t i = 0; i < count; ++i)
    if (!incoming[i]) enqueue(i);
  while (heads[0] != count || heads[1] != count) {
    const auto lane = heads[0] != count ? 0 : 1;
    const OpId call{static_cast<std::uint32_t>(heads[lane])};
    heads[lane] = next[call.value];
    if (heads[lane] == count) tails[lane] = count;
    order.push_back(call);
    for (std::size_t edge = offsets[call.value]; edge < offsets[call.value + 1]; ++edge) {
      const auto dependent = dependents[edge];
      if (!--incoming[dependent.value]) enqueue(dependent.value);
    }
  }
  return order;
}
}  // namespace abcd::source
#endif  // ABCD_SOURCE_REFERENCE_SCHEDULE_H_
