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
  std::size_t test_end = 0;
  bool multiple_backedges = false;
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
    if (p.target <= i) {
      target.multiple_backedges = target.latch != 0;
      target.latch = i + 1;
    }
  }
  if (edges.empty()) return {};
  std::vector<LayoutPoint> layout(graph.size());
  // A contiguous spine of pure tests can have two destinations: the
  // instruction following the last test, or that test's taken target.
  // Walk backwards once. An explicit entry splits the spine at that test.
  auto forward = [&](std::size_t i) {
    const auto& p = graph[i];
    return p.operation && Branch(p.operation->op) &&
           p.operation->op != Op::kBranch && p.target > i + 1;
  };
  for (std::size_t cursor = graph.size(); cursor;) {
    const auto last = --cursor;
    if (!forward(last)) continue;
    while (cursor && edges[cursor].sources.first == SIZE_MAX &&
           forward(cursor - 1)) {
      const auto target = graph[cursor - 1].target;
      if (target != last + 1 && target != graph[last].target) break;
      layout[--cursor].link = target == last + 1 ? PredicateLink::kToBody
                                                 : PredicateLink::kToTarget;
    }
    edges[cursor].test_end = last;
  }
  auto last_test = [&](std::size_t i) {
    return std::max(i, edges[i].test_end);
  };
  auto destination = [&](std::size_t i) { return graph[last_test(i)].target; };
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
            // An early backedge bypasses the latch. Make the final test
            // explicit when no other branch needs to enter that test.
            if (edges[region.start].multiple_backedges &&
                edges[i - 1].sources.first == SIZE_MAX) {
              header.loop = LoopKind::kUnconditional;
              layout[i - 1].transfer = Transfer::kExitTest;
            } else {
              header.loop = LoopKind::kPostTest;
              layout[i - 1].transfer = Transfer::kRepeat;
            }
          } else {
            layout[i - 1].transfer = Transfer::kLoopEnd;
            if (Branch(head.operation->op) &&
                head.operation->op != Op::kBranch &&
                destination(region.start) == i) {
              header.loop = LoopKind::kPreTest;
              header.transfer = Transfer::kWhile;
            } else {
              header.loop = LoopKind::kUnconditional;
            }
          }
        }
      } else {
        const auto split = destination(region.start);
        if (region.valid &&
            region.arm.Inside(split == i ? region.start : split, i)) {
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
        top.valid = top.arm.Inside(top.start, i);
        top.arm = {};
        top.delimiter = top.end;
      }
      // The header admits outside entries. For else, the only explicit
      // predecessor of its first instruction was checked at discovery.
      if (i != top.start && (top.loop || i != destination(top.start)))
        top.arm.Include(incoming);
    }
    if (!forward(i)) continue;
    const auto start = i;
    // No interior test can be an entry, a delimiter or a backward latch.
    i = last_test(start);
    const auto split = graph[i].target;
    if (split > limit) continue;
    const auto& jump = graph[split - 1];
    const auto sources = edges[split].sources;
    if (jump.operation && jump.operation->op == Op::kBranch &&
        jump.target > split && jump.target <= limit &&
        edges[split - 1].sources.first == SIZE_MAX &&
        sources.Inside(start, i + 1))
      stack.push_back({start, jump.target, split - 1, false});
    else
      stack.push_back({start, split, split, false});
  }
  // Only the nearest enclosing loop can own an unlabelled transfer.
  // A post-test continue executes the latch predicate, not the header.
  std::vector<std::size_t> loops;
  for (std::size_t i = 0; i < graph.size(); i = last_test(i) + 1) {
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
    if (destination(i) == end)
      layout[i].transfer = Transfer::kBreak;
    else if (destination(i) == restart)
      layout[i].transfer = Transfer::kContinue;
  }
  // Commit only groups owned by a proven region or loop transfer. For
  // rejected groups the original branches and their labels remain intact.
  for (std::size_t i = 0; i < graph.size(); ++i) {
    auto& step = layout[i];
    if (step.transfer == Transfer::kOriginal) {
      step.link = PredicateLink::kEnd;
      const auto& p = graph[i];
      if (p.operation && Branch(p.operation->op) && p.target != i + 1)
        layout[p.target].label = true;
      continue;
    }
    // Adjacent continues may also share a backwards target.
    if (step.transfer == Transfer::kContinue && i && !step.closes &&
        step.loop == LoopKind::kNone && edges[i].sources.first == SIZE_MAX &&
        layout[i - 1].transfer == Transfer::kContinue &&
        graph[i - 1].target == graph[i].target &&
        graph[i - 1].operation->op != Op::kBranch &&
        graph[i].operation->op != Op::kBranch)
      layout[i - 1].link = PredicateLink::kToTarget;
    i = last_test(i);
  }
  return layout;
}
}  // namespace abcd::native
