// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <span>
#include <vector>

#include "abcd/native/operation.h"

namespace abcd::native {
// Indexed by the original instruction, never by a copied or reordered graph.
enum class Transfer {
  kOriginal,
  kGuard,
  kElse,
  kRepeat,
  kExitTest,
  kLoopEnd,
  kWhile,
  kBreak,
  kContinue,
  kReturn,
  kFallthrough
};
enum class LoopKind { kNone, kPostTest, kPreTest, kUnconditional };
// A test either finishes the chain or decides one of the two outcomes.
// The other edge evaluates the next instruction in the original order.
enum class PredicateLink : unsigned char { kEnd, kToTarget, kToBody };
struct LayoutPoint {
  std::size_t closes = 0;
  Transfer transfer = Transfer::kOriginal;
  LoopKind loop = LoopKind::kNone;
  PredicateLink link = PredicateLink::kEnd;
  bool label = false;
};
// Borrowed for the duration of one backend emission. A backend cannot
// ask the analysis engine to choose a different layout while printing.
struct StructuredFunction {
  std::span<const Point> graph;
  std::span<const LayoutPoint> layout;
  std::size_t instructions;
  artifact::ByteOrder data_order;
};
// Empty for straight-line functions. Input has passed DecodeFlow and ABI
// checks.
std::vector<LayoutPoint> PlanControl(std::span<const Point> graph);
}  // namespace abcd::native
