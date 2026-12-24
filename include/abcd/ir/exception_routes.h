// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <iterator>
#include <span>

namespace abcd::ir {
// Frontends validate ordering, disjointness and target boundaries once.
// Keep the frontend's offset type and payload. No throwability is inferred.
template <class Routes, class Offset>
const typename Routes::value_type* ExceptionRouteAt(const Routes& routes,
                                                    Offset pc) {
  auto it = std::upper_bound(
      routes.begin(), routes.end(), pc,
      [](auto offset, const auto& route) { return offset < route.begin; });
  if (it == routes.begin()) return nullptr;
  --it;
  return pc < it->end ? &*it : nullptr;
}

// A pass-local view over immutable, disjoint half-open intervals. The
// candidate is the first interval ending after the last query. This also
// caches gaps. Nonlocal jumps and back edges retain logarithmic lookup.
template <class Route>
class ExceptionRouteCursor {
 public:
  explicit ExceptionRouteCursor(std::span<const Route> routes)
      : routes_(routes) {}

  template <class Offset>
  const Route* Find(Offset pc) {
    if (routes_.empty()) return nullptr;
    if (index_ && pc < routes_[index_ - 1].end) {
      Seek(routes_.first(index_), pc);
    } else if (index_ < routes_.size() && !(pc < routes_[index_].end)) {
      ++index_;
      if (index_ < routes_.size() && !(pc < routes_[index_].end))
        Seek(routes_.subspan(index_), pc);
    }
    if (index_ == routes_.size() || pc < routes_[index_].begin) return nullptr;
    return &routes_[index_];
  }

 private:
  template <class Offset>
  void Seek(std::span<const Route> range, Offset pc) {
    const auto it = std::upper_bound(
        range.begin(), range.end(), pc,
        [](auto offset, const auto& route) { return offset < route.end; });
    index_ = static_cast<std::size_t>(range.data() - routes_.data() +
                                      (it - range.begin()));
  }
  std::span<const Route> routes_;
  std::size_t index_ = 0;
};
}  // namespace abcd::ir
