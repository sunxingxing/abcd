// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SRC_PARALLEL_RANGES_H_
#define ABCD_SRC_PARALLEL_RANGES_H_

#include <algorithm>
#include <cstddef>
#include <future>
#include <system_error>
#include <vector>

namespace abcd::detail {
// Partition immutable input before export. The caller owns disjoint output
// slots and publishes in range order only after all tasks have joined.
inline std::size_t RangeCount(std::size_t count, unsigned workers) {
  return std::max<std::size_t>(1, std::min<std::size_t>(count, workers));
}
template<class Visit>
void VisitRanges(std::size_t count, std::size_t ranges, const Visit& visit) {
  if (ranges <= 1) {
    visit(0, 0, count);
    return;
  }
  std::vector<std::future<void>> pending;
  pending.reserve(ranges - 1);
  std::size_t first = 0;
  bool launch = true;
  for (std::size_t i = 0; i < ranges; ++i) {
    const auto last = first + (count - first) / (ranges - i);
    if (launch && i + 1 < ranges) {
      try {
        pending.push_back(std::async(std::launch::async, [&visit, i, first, last] {
          visit(i, first, last);
        }));
      } catch (const std::system_error&) {
        // A failed launch leaves its range and the suffix to the caller.
        launch = false;
      }
    } else {
      launch = false;
    }
    if (!launch) visit(i, first, last);
    first = last;
  }
  for (auto& task : pending) task.get();
}
}  // namespace abcd::detail
#endif
