// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/native/control_layout.h"

#include <algorithm>

namespace abcd::native {
namespace {
struct Incoming {
  std::size_t first = SIZE_MAX, last = 0;
  void Include(Incoming other) {
    first = std::min(first, other.first);
    last = std::max(last, other.last);
  }
  bool Inside(std::size_t begin, std::size_t end) const {
    return first == SIZE_MAX || (first >= begin && last < end);
  }
};
struct Boundary {
  Incoming sources;
  std::size_t latch = 0;
};
// A frame covers [start,end). The delimiter (else jump or loop latch)
// belongs to the frame and cannot be swallowed by a nested region.
struct Region {
  std::size_t start, end, delimiter;
  bool loop;
  Incoming entries{}, arm{};
  bool valid = true;
};
}  // namespace

std::vector<LayoutPoint> PlanControl(std::span<const Point> graph) {
  std::vector<Boundary> edges;
  for (std::size_t i = 0; i < graph.size(); ++i) {
    const auto& p = graph[i];
    if (!p.operation || !Branch(p.operation->op) || p.target == i + 1) continue;
    if (edges.empty()) edges.resize(graph.size());
    auto& target = edges[p.target];
    target.sources.Include({i, i});
    if (p.target <= i) target.latch = i + 1;
  }
  if (edges.empty()) return {};
  std::vector<LayoutPoint> layout(graph.size());
  std::vector<Region> stack;
  // Each explicit incoming edge contributes to its innermost interval.
  // Propagate extremes to the parent even when the child was rejected.
  for (std::size_t i = 0; i <= graph.size(); ++i) {
    while (!stack.empty() && stack.back().end == i) {
      auto region = stack.back();
      stack.pop_back();
      if (region.loop) {
        if (region.arm.Inside(region.start, region.end)) {
          auto& header = layout[region.start];
          const auto& head = graph[region.start];
          if (graph[i - 1].operation->op != Op::kBranch) {
            header.loop = LoopKind::kPostTest;
            layout[i - 1].transfer = Transfer::kRepeat;
          } else {
            layout[i - 1].transfer = Transfer::kLoopEnd;
            if (Branch(head.operation->op) &&
                head.operation->op != Op::kBranch && head.target == i) {
              header.loop = LoopKind::kPreTest;
              header.transfer = Transfer::kWhile;
            } else {
              header.loop = LoopKind::kUnconditional;
            }
          }
        }
      } else {
        const auto split = graph[region.start].target;
        if (region.valid &&
            region.arm.Inside(split == i ? region.start + 1 : split, i)) {
          layout[region.start].transfer = Transfer::kGuard;
          if (split != i) layout[split - 1].transfer = Transfer::kElse;
          ++layout[i].closes;
        }
      }
      if (!stack.empty()) {
        stack.back().entries.Include(region.entries);
        stack.back().arm.Include(region.entries);
      }
    }
    if (i == graph.size()) break;
    auto limit = stack.empty() ? graph.size() : stack.back().delimiter;
    const auto latch = edges[i].latch;
    if (latch && latch <= limit) {
      limit = latch - 1;
      stack.push_back({i, latch, limit, true});
    }
    const auto incoming = edges[i].sources;
    if (!stack.empty()) {
      auto& top = stack.back();
      top.entries.Include(incoming);
      if (!top.loop && i == top.delimiter) {
        top.valid = top.arm.Inside(top.start + 1, i);
        top.arm = {};
        top.delimiter = top.end;
      }
      // The header admits outside entries. For else, the only explicit
      // predecessor of its first instruction was checked at discovery.
      if (i != top.start && (top.loop || i != graph[top.start].target))
        top.arm.Include(incoming);
    }
    const auto& p = graph[i];
    if (!p.operation || !Branch(p.operation->op) ||
        p.operation->op == Op::kBranch || p.target <= i + 1 || p.target > limit)
      continue;
    const auto split = p.target;
    const auto& jump = graph[split - 1];
    const auto sources = edges[split].sources;
    if (jump.operation && jump.operation->op == Op::kBranch &&
        jump.target > split && jump.target <= limit &&
        edges[split - 1].sources.first == SIZE_MAX && sources.first == i &&
        sources.last == i)
      stack.push_back({i, jump.target, split - 1, false});
    else
      stack.push_back({i, split, split, false});
  }
  // Only the nearest enclosing loop can own an unlabelled transfer.
  // A post-test continue executes the latch predicate, not the header.
  std::vector<std::size_t> loops;
  for (std::size_t i = 0; i < graph.size(); ++i) {
    if (!loops.empty() && edges[loops.back()].latch == i) loops.pop_back();
    if (layout[i].loop != LoopKind::kNone) loops.push_back(i);
    const auto& p = graph[i];
    if (!p.operation || !Branch(p.operation->op) || p.target == i + 1 ||
        layout[i].transfer != Transfer::kOriginal || loops.empty())
      continue;
    const auto head = loops.back();
    const auto end = edges[head].latch;
    const auto restart =
        layout[head].loop == LoopKind::kPostTest ? end - 1 : head;
    if (p.target == end)
      layout[i].transfer = Transfer::kBreak;
    else if (p.target == restart)
      layout[i].transfer = Transfer::kContinue;
  }
  // Combine adjacent tests only when the next predicate is reached
  // exclusively through fallthrough. No flag writer can intervene.
  for (std::size_t i = 1; i < graph.size(); ++i) {
    auto& prev = layout[i - 1];
    const auto& next = layout[i];
    if (next.loop != LoopKind::kNone || next.closes ||
        edges[i].sources.first != SIZE_MAX ||
        graph[i - 1].target != graph[i].target)
      continue;
    if (prev.transfer == Transfer::kGuard &&
        next.transfer == Transfer::kGuard) {
      prev.more_conditions = true;
      --layout[graph[i].target].closes;
    } else if ((prev.transfer == Transfer::kWhile ||
                prev.transfer == Transfer::kBreak ||
                prev.transfer == Transfer::kContinue) &&
               next.transfer == (prev.transfer == Transfer::kWhile
                                     ? Transfer::kBreak
                                     : prev.transfer) &&
               graph[i - 1].operation->op != Op::kBranch &&
               graph[i].operation->op != Op::kBranch) {
      prev.more_conditions = true;
    }
  }
  for (std::size_t i = 0; i < graph.size(); ++i) {
    const auto& p = graph[i];
    if (p.operation && Branch(p.operation->op) && p.target != i + 1 &&
        layout[i].transfer == Transfer::kOriginal)
      layout[p.target].label = true;
  }
  return layout;
}
}  // namespace abcd::native
