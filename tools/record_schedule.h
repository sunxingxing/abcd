// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_TOOLS_RECORD_SCHEDULE_H_
#define ABCD_TOOLS_RECORD_SCHEDULE_H_

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "abcd/abc/metadata_index.h"

namespace abcd::tools {

// Only the permutation survives setup. Never reorder the selection itself:
// cache probes and diagnostic rows are addressed by the original ordinal.
class RecordSchedule {
 public:
  RecordSchedule() = default;
  RecordSchedule(std::span<const abc::RecordInfo> records,
                 std::span<const std::size_t> selected, std::size_t prefetched) {
    // Bucket zero includes confirmed cache hits and records without code.
    // Positive byte counts in [2^k, 2^(k+1)) share one bucket.
    constexpr auto kBuckets = std::numeric_limits<std::uint64_t>::digits + 1;
    std::array<std::size_t, kBuckets> offsets{};
    std::vector<std::uint8_t> buckets;
    buckets.reserve(selected.size());
    for (std::size_t i = 0; i < selected.size(); ++i) {
      const auto bucket = i < prefetched ? 0 : std::bit_width(records[selected[i]].instruction_bytes);
      ++offsets[bucket];
      buckets.push_back(static_cast<std::uint8_t>(bucket));
    }
    std::size_t next = 0;
    for (auto& count : offsets) {
      if (count == selected.size()) return;  // Uniform sizes need no permutation.
      const auto start = next;
      next += count;
      count = start;
    }
    ordinals_.resize(selected.size());
    for (std::size_t i = 0; i < selected.size(); ++i) ordinals_[offsets[buckets[i]]++] = i;
  }

  std::span<const std::size_t> Ordinals() const { return ordinals_; }

 private:
  std::vector<std::size_t> ordinals_;
};

}  // namespace abcd::tools
#endif
