// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

#include "abcd/abc/method_body.h"

namespace abcd::source {

// A handler always receives the union of pre-instruction slot bits. Once a
// region has propagated a bit, no other site in that region can add it again.
// The third column preserves handler validation even on a zero-slot visit.
class ResumeSlotRegions {
 public:
  explicit ResumeSlotRegions(std::span<const abc::TryRegion> regions) : regions_(regions) {
    if (regions.size() <= 1) return;
    for (std::size_t i = 0; i < regions.size(); ++i)
      if (regions[i].length && regions[i].handler_count) order_.push_back(i);
    std::ranges::sort(order_, {}, [&](auto i) { return regions[i].offset; });
    if (!order_.empty()) {
      if (order_.size() > maxima_.max_size() / 4) throw std::length_error("resume regions");
      maxima_.resize(4 * order_.size());
      Build(1, 0, order_.size());
    }
  }

  template<class F>
  void Visit(abc::CodeOffset pc, std::uint8_t slots, F emit) {
    if (regions_.size() == 1) {
      const auto& r = regions_.front();
      if (pc >= r.offset && pc.value - r.offset.value < r.length) emit(r);
      return;
    }
    if (order_.empty()) return;
    hits_.clear();
    Collect(1, 0, order_.size(), pc, slots | 4u);
    // Keep the original pending-stack order, including coincident intervals.
    std::ranges::sort(hits_);
    for (auto i : hits_) emit(regions_[i]);
  }

 private:
  using Ends = std::array<std::uint64_t, 3>;
  void Merge(std::size_t node) {
    for (std::size_t i = 0; i < 3; ++i)
      maxima_[node][i] = std::max(maxima_[node * 2][i], maxima_[node * 2 + 1][i]);
  }
  void Build(std::size_t node, std::size_t lo, std::size_t hi) {
    if (hi - lo == 1) {
      const auto& r = regions_[order_[lo]];
      maxima_[node].fill(std::uint64_t{r.offset.value} + r.length);
      return;
    }
    const auto mid = lo + (hi - lo) / 2;
    Build(node * 2, lo, mid);
    Build(node * 2 + 1, mid, hi);
    Merge(node);
  }
  // Logarithmic depth. Skip subtrees outside the PC or exhausted for these bits.
  void Collect(std::size_t node, std::size_t lo, std::size_t hi, abc::CodeOffset pc, unsigned bits) {
    if (regions_[order_[lo]].offset > pc) return;
    auto& ends = maxima_[node];
    for (std::size_t i = 0; i < 3; ++i)
      if (ends[i] <= pc.value) bits &= ~(1u << i);
    if (!bits) return;
    if (hi - lo == 1) {
      hits_.push_back(order_[lo]);
      for (std::size_t i = 0; i < 3; ++i)
        if (bits & (1u << i)) ends[i] = 0;
      return;
    }
    const auto mid = lo + (hi - lo) / 2;
    Collect(node * 2, lo, mid, pc, bits);
    Collect(node * 2 + 1, mid, hi, pc, bits);
    Merge(node);
  }
  std::span<const abc::TryRegion> regions_;
  std::vector<std::size_t> order_, hits_;
  std::vector<Ends> maxima_;
};

// Index the original body, never the partially compacted layout.
class EmptyTryEntries {
 public:
  explicit EmptyTryEntries(const abc::MethodBody& body) {
    for (const auto& region : body.tries) {
      if (!region.handler_count) continue;
      if (region.first_handler >= body.handlers.size() ||
          region.handler_count > body.handlers.size() - region.first_handler) {
        handlers_.clear();
        return;
      }
      for (std::size_t h = 0; h < region.handler_count; ++h)
        handlers_.push_back(body.handlers[std::size_t{region.first_handler} + h].offset);
    }
    std::ranges::sort(handlers_);
    for (std::size_t i = 0; i < body.instructions.size(); ++i)
      if (const auto target = body.instructions[i].branch_target) branches_.push_back({*target, i});
    std::ranges::sort(branches_, {}, &Branch::target);
  }

  // The candidate has exactly one handler, immediately after its jump and
  // strictly inside (start, end). Count occurrences, including shared PCs.
  bool Entered(abc::CodeOffset start, abc::CodeOffset end, std::size_t begin, std::size_t past) const {
    const auto own = std::ranges::upper_bound(handlers_, start);
    if (own == handlers_.end() || *own >= end || (own + 1 != handlers_.end() && own[1] < end)) return true;
    // No other handler lies inside. Thus the next surviving candidate starts
    // at or after the last instruction here. A target is scanned at most twice.
    auto branch = std::ranges::upper_bound(branches_, start, {}, &Branch::target);
    for (; branch != branches_.end() && branch->target < end; ++branch)
      if (branch->source < begin || branch->source >= past) return true;
    return false;
  }

 private:
  struct Branch { abc::CodeOffset target; std::size_t source; };
  std::vector<abc::CodeOffset> handlers_;
  std::vector<Branch> branches_;
};
}  // namespace abcd::source
