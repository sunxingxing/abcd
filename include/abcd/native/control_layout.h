// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <span>
#include <vector>

#include "abcd/native/operation.h"

namespace abcd::native {
// Indexed by the original instruction, never by a copied or reordered graph.
enum class Transfer { kOriginal, kGuard, kElse, kRepeat };
struct LayoutPoint {
  std::size_t closes = 0;
  Transfer transfer = Transfer::kOriginal;
  bool loop = false;
  bool label = false;
};
// Empty for straight-line functions. Input has passed DecodeFlow and ABI
// checks.
std::vector<LayoutPoint> PlanControl(std::span<const Point> graph);
}  // namespace abcd::native
