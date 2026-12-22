// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CONTROL_REGION_INTERVAL_H_
#define ABCD_SOURCE_CONTROL_REGION_INTERVAL_H_

#include "abcd/analysis/dominators.h"

#include <algorithm>
#include <cstdint>
#include <span>

namespace abcd::source {
// D(header) minus D(follow), in the preorder of one dominator tree.
// The caller proves that the exclusive follow is a direct child and
// verifies the physical boundary separately. No graph storage is owned.
struct ControlRegionInterval {
  ControlRegionInterval(const analysis::DominatorNode& header,
                        const analysis::DominatorNode& follow)
      : begin(header.begin), cut(follow.begin), resume(follow.end), end(header.end) {}

  bool Contains(std::uint32_t position) const {
    return begin <= position && position < end && (position < cut || position >= resume);
  }
  std::uint32_t Size() const { return (cut - begin) + (end - resume); }
  std::uint32_t Count(std::span<const std::uint32_t> prefix) const {
    return (prefix[cut] - prefix[begin]) + (prefix[end] - prefix[resume]);
  }
  template<class Input, class Output>
  void Copy(Input order, Output out) const {
    out = std::copy(order + begin, order + cut, out);
    std::copy(order + resume, order + end, out);
  }

  const std::uint32_t begin, cut, resume, end;
};
}  // namespace abcd::source
#endif
