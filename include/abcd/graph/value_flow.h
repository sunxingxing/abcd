// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <cstddef>
#include <memory_resource>
#include <type_traits>
#include <vector>

namespace abcd::graph {
enum class PropagationOrder { kDepthFirst, kFirstInFirstOut };

// Queue storage belongs to the analysis. Membership is resolved anew on
// every operation so a growing block table may relocate between visits.
template <PropagationOrder order, class Storage, class Membership>
class PropagationQueue {
  using Id = typename Storage::value_type;

 public:
  PropagationQueue(Storage& pending, Membership membership)
      : pending_(pending), membership_(membership) {
    pending_.clear();
  }
  bool Empty() const {
    if constexpr (order == PropagationOrder::kFirstInFirstOut) return !live_;
    return pending_.empty();
  }
  void Schedule(Id id) {
    if constexpr (!std::is_same_v<Membership, std::nullptr_t>) {
      auto& queued = membership_(id);
      if (queued) return;
      queued = true;
    }
    if constexpr (order == PropagationOrder::kFirstInFirstOut) {
      // Initialize slots lazily. Only a full, wrapped ring needs to be
      // linearized, just before vector growth changes its modulus.
      const auto capacity = pending_.capacity();
      if (live_ == capacity && head_) {
        std::rotate(pending_.begin(), pending_.begin() + head_, pending_.end());
        head_ = 0;
      }
      auto tail = head_ + live_;
      if (tail >= capacity && live_ < capacity) tail -= capacity;
      ++live_;
      if (tail < pending_.size()) {
        pending_[tail] = id;
        return;
      }
    }
    pending_.push_back(id);
  }
  Id Next() {
    const auto id = [&] {
      if constexpr (order == PropagationOrder::kFirstInFirstOut) {
        const auto next = pending_[head_++];
        --live_;
        if (!live_ || head_ == pending_.capacity()) head_ = 0;
        return next;
      } else {
        const auto next = pending_.back();
        pending_.pop_back();
        return next;
      }
    }();
    // Clear before transfer so self-edges can schedule another visit.
    if constexpr (!std::is_same_v<Membership, std::nullptr_t>)
      membership_(id) = false;
    return id;
  }

 private:
  Storage& pending_;
  Membership membership_;
  std::size_t head_ = 0, live_ = 0;
};

// One immutable dependency projection per solve. Roots can schedule
// initialized facts or offer contributions. Always merge before coalescing:
// a queued node reads the latest fact when expanded. One-shot domains
// already suppress duplicates and need no additional membership storage.
template <PropagationOrder order = PropagationOrder::kDepthFirst, class Id,
          class Merge, class Roots, class Expand,
          class Membership = std::nullptr_t>
void PropagateValues(std::pmr::vector<Id>& pending, Merge merge, Roots roots,
                     Expand expand, Membership membership = nullptr) {
  PropagationQueue<order, std::pmr::vector<Id>, Membership> queue(pending,
                                                                  membership);
  const auto schedule = [&](Id id) { queue.Schedule(id); };
  const auto offer = [&](Id id, const auto& input) {
    if (merge(id, input)) schedule(id);
  };
  roots(schedule, offer);
  while (!queue.Empty()) expand(queue.Next(), offer);
  pending.clear();
}
}  // namespace abcd::graph
