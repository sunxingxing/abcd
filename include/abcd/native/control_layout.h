// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstddef>
#include <map>
#include <span>
#include <vector>

#include "abcd/graph/predicate_graph.h"
#include "abcd/ir/exception_routes.h"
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
using PredicateJoin = graph::Junction;
struct LayoutPoint {
  std::size_t closes = 0;
  // A leaf can start or end nested groups, never both. Positive opens
  // parentheses and negative closes them. No expression tree is copied.
  std::ptrdiff_t grouping = 0;
  Transfer transfer = Transfer::kOriginal;
  LoopKind loop = LoopKind::kNone;
  bool negated = false;
  PredicateJoin after = PredicateJoin::kLeaf;
  bool label = false;
};
// Physical instruction IDs remain stable when a structured traversal
// changes block order. Scope boundaries have no instruction of their own.
struct LayoutRange {
  enum class Kind {
    kBlock,
    kElse,
    kEnd,
    kLoop,
    kBreak,
    kContinue,
    kBeginScope,
    kEndScope,
    kLeave
  };
  Kind kind;
  std::size_t first = 0, end = 0;
};
struct ControlLayout {
  std::vector<LayoutPoint> points;
  std::vector<LayoutRange> ranges;
};
// A protected call owns an exceptional edge, not another normal successor.
// Calls sharing a landing address borrow one decoded cleanup body.
struct CleanupPath {
  std::uint64_t landing, resume;
  // Borrow the method's unwind index. Synthetic dispatch has no machine PC.
  std::span<const artifact::FrameRow> frames;
  std::size_t first_machine = 0;
  std::vector<Point> graph;
  std::size_t leaders, instructions;
  std::size_t entry_slot, entry_count;
  bool has_backward_edge;
  ControlLayout layout;

  // Cache only the interval lookup. A back edge can reenter any row.
  const artifact::FrameRow* FrameAt(std::size_t index,
                                    const artifact::FrameRow* previous) const {
    const auto pc = graph[index].original_word * 4;
    if (previous && previous->begin <= pc && pc < previous->end)
      return previous;
    return ir::ExceptionRouteAt(frames, pc);
  }
};
struct CleanupEdge {
  const CleanupPath* path;
  std::uint64_t landing;
};
struct CleanupPlan {
  CleanupPlan() = default;
  CleanupPlan(const CleanupPlan&) = delete;
  CleanupPlan& operator=(const CleanupPlan&) = delete;
  std::map<std::size_t, CleanupPath> paths;
  // Stable references into paths. Only the owning method may mutate edges.
  std::map<std::size_t, CleanupEdge> edges;
};
// Borrowed for the duration of one backend emission. A backend cannot
// ask the analysis engine to choose a different layout while printing.
struct StructuredFunction {
  std::span<const Point> graph;
  const ControlLayout& layout;
  std::size_t instructions;
  artifact::ByteOrder data_order;
  const CleanupPlan* cleanups = nullptr;
  const CleanupPath* cleanup_body = nullptr;
};
// Empty for straight-line functions. Input has passed DecodeFlow and ABI
// checks.
ControlLayout PlanControl(std::span<const Point> graph);
// Every reachable block must have a route to a verified resume terminal.
bool PlanCleanupControl(CleanupPath& path);
}  // namespace abcd::native
