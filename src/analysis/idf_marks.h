// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_IDF_MARKS_H_
#define ABCD_ANALYSIS_IDF_MARKS_H_

#include <algorithm>
#include <map>
#include <memory_resource>

#include "abcd/analysis/normal_flow.h"

namespace abcd::analysis::detail {
// A standalone query uses sparse marks. A batch can borrow one row per block
// from its SSA builder. A new binding gets a new generation in O(1) and cannot
// see the previous binding's definitions, live-in set, or reported frontier.
class IdfMarks {
 public:
  enum Flag : std::uint32_t { kDefinition = 1, kLive = 2, kFrontier = 4 };
  static constexpr std::uint32_t kGenerationStep = 2 * kFrontier;

  explicit IdfMarks(std::pmr::memory_resource* memory,
                    std::span<std::uint32_t> rows = {})
      : rows_(rows), sparse_(memory) {}

  void NextBinding() {
    sparse_.clear();
    generation_ += kGenerationStep;
    if (!generation_) {
      std::ranges::fill(rows_, 0);
      generation_ = kGenerationStep;
    }
    size_ = 0;
  }

  std::uint32_t Mark(BlockId id, Flag flag, std::uint32_t excluded = 0) {
    if (rows_.empty()) {
      auto& row = sparse_[id];
      const auto previous = row;
      if (!(previous & excluded)) row |= flag;
      return previous;
    }
    auto& row = rows_[id.value];
    if ((row & ~kFlagMask) != generation_) {
      row = generation_ | flag;
      ++size_;
      return 0;
    }
    const auto previous = row & kFlagMask;
    if (!(previous & excluded)) row |= flag;
    return previous;
  }

  [[nodiscard]] std::size_t Size() const {
    return rows_.empty() ? sparse_.size() : size_;
  }

 private:
  static constexpr auto kFlagMask = kGenerationStep - 1;
  std::span<std::uint32_t> rows_;
  std::pmr::map<BlockId, std::uint32_t> sparse_;
  std::uint32_t generation_ = kGenerationStep;
  std::size_t size_ = 0;
};
}  // namespace abcd::analysis::detail
#endif  // ABCD_ANALYSIS_IDF_MARKS_H_
