// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <iterator>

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
}  // namespace abcd::ir
