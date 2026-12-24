// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <memory_resource>
#include <type_traits>
#include <vector>

namespace abcd::graph {
enum class PropagationOrder { kDepthFirst, kFirstInFirstOut };

// One immutable dependency projection per solve. Roots can schedule
// initialized facts or offer contributions. Always merge before coalescing:
// a queued node reads the latest fact when expanded. One-shot domains
// already suppress duplicates and need no additional membership storage.
template <PropagationOrder order = PropagationOrder::kDepthFirst, class Id,
          class Merge, class Roots, class Expand,
          class Membership = std::nullptr_t>
void PropagateValues(std::pmr::vector<Id>& pending, Merge merge, Roots roots,
                     Expand expand, Membership membership = nullptr) {
  pending.clear();
  const auto schedule = [&](Id id) {
    if constexpr (!std::is_same_v<Membership, std::nullptr_t>) {
      auto& queued = membership(id);
      if (queued) return;
      queued = true;
    }
    pending.push_back(id);
  };
  const auto offer = [&](Id id, const auto& input) {
    if (merge(id, input)) schedule(id);
  };
  roots(schedule, offer);
  std::size_t head = 0;
  while (head < pending.size()) {
    const auto id = [&] {
      if constexpr (order == PropagationOrder::kFirstInFirstOut)
        return pending[head++];
      else {
        const auto next = pending.back();
        pending.pop_back();
        return next;
      }
    }();
    // Clear before transfer so self-edges can schedule another visit.
    if constexpr (!std::is_same_v<Membership, std::nullptr_t>)
      membership(id) = false;
    expand(id, offer);
  }
  pending.clear();
}
}  // namespace abcd::graph
