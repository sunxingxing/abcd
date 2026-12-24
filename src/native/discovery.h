// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <map>

#include "abcd/native/recover.h"

namespace abcd::native::detail {
// The execution window bounds addresses, not allocation. Map nodes keep
// references to the current instruction stable across late edge expansion.
class DiscoveryGraph {
 public:
  std::size_t size() const { return limit_; }
  void SetLimit(std::size_t limit) { limit_ = limit; }
  Point& operator[](std::size_t i) { return points_[i]; }
  const Point& operator[](std::size_t i) const { return points_.at(i); }
  std::size_t extent() const {
    return points_.empty() ? 0 : points_.rbegin()->first + 1;
  }

 private:
  std::size_t limit_ = 0;
  std::map<std::size_t, Point> points_;
};
}  // namespace abcd::native::detail
