// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ARRAY_PATTERN_REGIONS_H_
#define ABCD_SOURCE_ARRAY_PATTERN_REGIONS_H_

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

#include "abcd/abc/method_body.h"

namespace abcd::source {
// Built lazily for one immutable method. Equal starts retain file order so
// equally specific catch-all regions have the same priority as a linear scan.
class ArrayPatternRegions {
  struct Entry {
    abc::CodeOffset pc;
    std::size_t region;
  };

 public:
  explicit ArrayPatternRegions(const abc::MethodBody& body) : body_(body) {}

  auto StartingAt(abc::CodeOffset pc) {
    IndexStarts();
    return std::ranges::equal_range(starts_, pc, {}, &Entry::pc);
  }

  // A successful query also selects the enclosing regions whose handlers
  // must see no removed register writes on the ordinary (non-replay) path.
  bool Closed(abc::CodeOffset begin, abc::CodeOffset end,
              std::span<const std::size_t> consumed, const std::vector<bool>& folded) {
    IndexStarts();
    IndexHandlers();
    enclosing_.clear();
    for (auto r : consumed) consumed_[r] = true;
    const bool result = Check(begin, end, folded);
    for (auto r : consumed) consumed_[r] = false;
    return result;
  }

  std::span<const std::size_t> Enclosing() const { return enclosing_; }

 private:
  void IndexStarts() {
    if (!starts_.empty()) return;
    starts_.reserve(body_.tries.size());
    for (std::size_t r = 0; r < body_.tries.size(); ++r)
      starts_.push_back({body_.tries[r].offset, r});
    if (!std::ranges::is_sorted(starts_, {}, &Entry::pc))
      std::ranges::stable_sort(starts_, {}, &Entry::pc);
  }

  void IndexHandlers() {
    if (!max_end_.empty()) return;
    consumed_.resize(starts_.size());
    max_end_.reserve(starts_.size());
    handlers_.reserve(body_.handlers.size());
    std::uint32_t limit = 0;
    for (auto [pc, r] : starts_) {
      const auto& region = body_.tries[r];
      limit = std::max(limit, pc.value + region.length);
      max_end_.push_back(limit);
      for (std::size_t h = region.first_handler;
           h < body_.handlers.size() && h - region.first_handler < region.handler_count; ++h)
        handlers_.push_back({body_.handlers[h].offset, r});
    }
    std::ranges::sort(handlers_, {}, &Entry::pc);
  }

  bool Check(abc::CodeOffset begin, abc::CodeOffset end, const std::vector<bool>& folded) {
    const auto ignored = [&](std::size_t r) {
      const auto pc = body_.tries[r].offset;
      return consumed_[r] || (folded[r] && pc >= begin && pc < end);
    };
    // Even a disjoint region can dispatch into the pattern.
    auto handler = std::ranges::lower_bound(handlers_, begin, {}, &Entry::pc);
    for (; handler != handlers_.end() && handler->pc < end; ++handler)
      if (!ignored(handler->region)) return false;

    // Stop once all earlier intervals end at or before begin.
    auto it = std::ranges::lower_bound(starts_, end, {}, &Entry::pc);
    while (it != starts_.begin()) {
      --it;
      if (max_end_[it - starts_.begin()] <= begin.value) break;
      const auto r = it->region;
      const auto last = it->pc.value + body_.tries[r].length;
      if (last <= begin.value || consumed_[r]) continue;
      if (it->pc <= begin && last >= end.value) {
        // A folded region starting at begin still contributes exceptional exits.
        enclosing_.push_back(r);
      } else if (!ignored(r)) {
        return false;
      }
    }
    return true;
  }

  const abc::MethodBody& body_;
  std::vector<Entry> starts_, handlers_;
  std::vector<std::uint32_t> max_end_;
  std::vector<bool> consumed_;
  std::vector<std::size_t> enclosing_;
};
}  // namespace abcd::source

#endif
