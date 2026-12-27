// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <iterator>
#include <map>
#include <memory_resource>
#include <optional>

#include "abcd/ir/memory_range.h"

namespace abcd::native::detail {
// Disjoint writes in one block. Only untouched bytes can inherit a
// predecessor definition. A fragment of a write never identifies a value.
class FrameDefinitions {
  using Offset = ir::MemoryRange::Offset;
  struct Write {
    Offset end;
    std::uint32_t definition;
    // Two stores of the same register value are different effects.
    std::uint32_t site = UINT32_MAX;
  };

 public:
  explicit FrameDefinitions(std::pmr::memory_resource& resource) : writes_(&resource) {}
  FrameDefinitions(const FrameDefinitions&) = delete;
  FrameDefinitions& operator=(const FrameDefinitions&) = delete;
  FrameDefinitions(FrameDefinitions&&) = default;
  FrameDefinitions& operator=(FrameDefinitions&&) = default;

  void Barrier() {
    writes_.clear();
    blocked_ = true;
  }

  // A closed private callee may use any byte below its entry SP. Block
  // inherited definitions there even if this block had no prior stores.
  // A straddling write still hides older definitions above the boundary.
  void PrivateCall() {
    blocked_below_stack_ = true;
    while (!writes_.empty() && writes_.begin()->first < 0) {
      auto first = writes_.begin();
      if (first->second.end > 0) {
        first->second = {first->second.end, 0};
        break;
      }
      writes_.erase(first);
    }
  }

  void Store(ir::MemoryRange range, std::uint32_t definition, std::uint32_t site = UINT32_MAX) {
    if (range.begin >= range.end) {
      Barrier();
      return;
    }
    auto next = writes_.lower_bound(range.begin);
    // Keep both uncovered ends blocked even if a single old write spans
    // the entire new interval. After a barrier the gaps already block.
    auto covered_end = range.end;
    if (next != writes_.begin()) {
      auto prior = std::prev(next);
      if (prior->second.end > range.begin) {
        covered_end = prior->second.end;
        if (blocked_) writes_.erase(prior);
        else prior->second = {range.begin, 0};
      }
    }
    // A complete write is still identifiable when the stored bits are
    // unknown. Fragments and barriers never carry a physical site.
    const Write current{range.end, definition, site};
    if (next != writes_.end() && next->first == range.begin) {
      covered_end = next->second.end;
      next->second = current;
      ++next;
    } else {
      writes_.emplace_hint(next, range.begin, current);
    }
    while (next != writes_.end() && next->first < range.end) {
      covered_end = next->second.end;
      next = writes_.erase(next);
    }
    if (!blocked_ && covered_end > range.end)
      writes_.emplace_hint(next, range.end, Write{covered_end, 0});
  }

  // nullopt is transparent, zero blocks the search, and only an exact
  // nonzero definition can supply the reload's normal-edge dependency.
  std::optional<std::uint32_t> Lookup(ir::MemoryRange range, std::uint32_t* site = nullptr) const {
    if (site) *site = UINT32_MAX;
    if (range.begin >= range.end) return 0;
    const auto limit = writes_.lower_bound(range.end);
    if (limit != writes_.begin()) {
      const auto& [begin, write] = *std::prev(limit);
      if (begin == range.begin && write.end == range.end) {
        if (site) *site = write.site;
        return write.definition;
      }
      if (write.end > range.begin) return 0;
    }
    if (blocked_ || (blocked_below_stack_ && range.begin < 0)) return 0;
    return std::nullopt;
  }

 private:
  std::pmr::map<Offset, Write> writes_;
  bool blocked_ = false;
  bool blocked_below_stack_ = false;
};
}  // namespace abcd::native::detail
