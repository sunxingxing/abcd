// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_RECOVERY_SCRATCH_H_
#define ABCD_SOURCE_RECOVERY_SCRATCH_H_
#include "tree_checks.h"
#include <limits>
#include <memory_resource>
#include <memory>
namespace abcd::source {
template<class T, class Allocator>
bool GrowSyntax(std::vector<T, Allocator>& items, std::size_t additional) {
  constexpr auto kMax = std::numeric_limits<std::uint32_t>::max();
  if (items.size() > kMax || additional > kMax - items.size()) return false;
  const auto required = items.size() + additional;
  const auto previous = items.capacity();
  if (required <= previous) return true;
  const auto limit = std::min(std::size_t{kMax}, items.max_size());
  if (required > limit) return false;
  const auto geometric = previous > limit / 2 ? limit : 2 * previous;
  items.reserve(std::max(required, geometric));
  return items.capacity() <= limit;
}
}
#endif
