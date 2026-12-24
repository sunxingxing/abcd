// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <numeric>

#include "discovery.h"

namespace abcd::native::detail {
// Offsets are relative to the function. Unwind rows describe machine
// state, not connectivity. Each call retains its own ABI checks.
struct LandingSite {
  std::size_t offset, call;
};

// Partition reachable instructions by connectivity, not by address ranges.
// A join, including one reached via a backward jump, has just one owner.
class CleanupComponents {
 public:
  explicit CleanupComponents(std::size_t size)
      : parent_(size), weight_(size, 1) {
    std::iota(parent_.begin(), parent_.end(), std::size_t{});
  }
  std::size_t Root(std::size_t i) {
    while (i != parent_[i]) {
      parent_[i] = parent_[parent_[i]];
      i = parent_[i];
    }
    return i;
  }
  void Connect(std::size_t i, std::size_t j) {
    i = Root(i);
    j = Root(j);
    if (i == j) return;
    if (weight_[i] < weight_[j]) std::swap(i, j);
    parent_[j] = i;
    weight_[i] += weight_[j];
  }
  std::size_t Size(std::size_t root) const { return weight_[root]; }

 private:
  std::vector<std::size_t> parent_, weight_;
};

template <class Resume>
bool BuildCleanupRegions(artifact::Bytes code, std::uint64_t base,
                         Decoder decoder, const Flow& normal,
                         std::span<const artifact::FrameRow> frames,
                         std::span<const LandingSite> sites, CleanupPlan& plan,
                         Resume resume) {
  const auto first = sites.front().offset;
  if (first % 4 || first >= code.size() || code.size() % 4) return false;
  const auto bytes = code.subspan(first);
  SparseFlow sparse;
  sparse.graph.SetLimit(bytes.size() / 4);
  std::vector<std::size_t> entries;
  for (const auto& site : sites) {
    if (site.offset % 4 || site.offset < first || site.offset >= code.size())
      return false;
    const auto word = (site.offset - first) / 4;
    if (!entries.empty() && entries.back() == word) continue;
    entries.push_back(word);
    if (ExtendFlow<true>(bytes, decoder, sparse,
                         artifact::VirtualAddress{base + first}, word,
                         nullptr) ||
        sparse.has_register_targets || sparse.has_exit)
      return false;
  }
  if (sparse.calls.empty()) return false;
  Flow dense;
  sparse.graph.Compact(dense, sparse.calls);
  auto& points = dense.graph;
  const bool multiple = entries.size() > 1;
  std::uint32_t indices = 0;
  CleanupComponents groups(multiple ? points.size() : 0);
  for (std::size_t i = 0; i < points.size(); ++i) {
    auto& point = points[i];
    if (!point.operation) continue;
    auto& op = *point.operation;
    const auto physical = first / 4 + point.Word(i);
    if (physical >= normal.graph.size() || normal.graph[physical].operation)
      return false;
    point.original_word = physical;
    if (op.op == Op::kCall) {
      const auto pc = base + physical * 4;
      const auto target = RelativeTarget(pc, op.displacement);
      if (!target || !resume(*target)) return false;
      op.op = Op::kResume;
      op.value = *target;
      continue;
    }
    // The ABI validates all cleanup accesses as frame-local, including
    // those encoded with a general base rather than SP.
    if (op.op == Op::kLoad) plan.reads_stack = true;
    if (!multiple) {
      indices |= MemoryIndexMask(op);
      continue;
    }
    const auto path = LocalPath(op.op);
    if (ir::HasTaken(path)) groups.Connect(i, point.target);
    if (ir::HasNext(path)) groups.Connect(i, i + 1);
  }
  auto bind = [&](Point& point) {
    return std::exchange(point.operation->value,
                         base + point.original_word * 4 + 4);
  };
  auto create = [&](std::size_t offset, std::size_t count) -> CleanupPath& {
    const auto slot = plan.paths.size();
    auto& path = plan.paths.try_emplace(offset).first->second;
    path.landing = base + offset;
    path.frames = frames;
    path.entry_slot = slot;
    path.entry_count = count;
    path.leaders = 0;
    path.has_backward_edge = false;
    return path;
  };
  if (!multiple) {
    auto& path = create(first, 1);
    path.instructions = sparse.instructions;
    path.leaders = sparse.leaders;
    path.stack_indices = indices;
    path.resume = points[dense.calls.front()].operation->value;
    for (auto site : dense.calls)
      if (bind(points[site]) != path.resume) return false;
    for (std::size_t i = 0; i < points.size(); ++i)
      if (points[i].operation && Branch(points[i].operation->op) &&
          points[i].target <= i)
        path.has_backward_edge = true;
    path.graph = std::move(points);
    for (const auto& site : sites)
      plan.edges.emplace(site.call, CleanupEdge{&path, path.landing});
    return true;
  }

  struct Region {
    std::vector<std::size_t> roots;
    CleanupPath* path = nullptr;
    bool bound = false;
    bool started = false;
  };
  std::map<std::size_t, Region> regions;
  auto index = [&](std::size_t word) { return sparse.graph[word].target; };
  for (auto word : entries) {
    const auto i = index(word);
    regions[groups.Root(i)].roots.push_back(i);
  }
  // The virtual entry selects the physical landing once. All machine
  // branches below it retain their original targets, even on loop reentry.
  std::vector<std::size_t> local(points.size());
  for (auto& [root, region] : regions) {
    const auto& roots = region.roots;
    auto& path = create(points[roots.front()].original_word * 4, roots.size());
    region.path = &path;
    path.instructions = groups.Size(root);
    path.graph.reserve(path.instructions + roots.size());
    // A later entry in the first run of no-ops can select the same body.
    // Keep its original address for the host and count every physical word.
    auto first_effect = roots.front();
    while (first_effect < roots.back() && points[first_effect].operation &&
           points[first_effect].operation->op == Op::kNop)
      ++first_effect;
    for (std::size_t n = 1; n < roots.size(); ++n) {
      if (roots[n] <= first_effect) continue;
      auto& test = path.graph.emplace_back();
      test.operation = Operation{Op::kLandingIs, 64};
      test.operation->value = base + points[roots[n]].original_word * 4;
      test.target = roots[n];
      test.leader = path.leaders++;
    }
  }
  for (std::size_t i = 0; i < points.size(); ++i) {
    auto& point = points[i];
    if (!point.operation) continue;
    auto& region = regions.at(groups.Root(i));
    auto& path = *region.path;
    if (!region.started && i != region.roots.front()) {
      auto& jump = path.graph.emplace_back();
      jump.operation = Operation{Op::kBranch, 64};
      jump.target = region.roots.front();
      jump.leader = path.leaders++;
    }
    if (!region.started) path.first_machine = path.graph.size();
    region.started = true;
    if (point.operation->op == Op::kResume) {
      const auto addr = bind(point);
      if (region.bound && path.resume != addr) return false;
      path.resume = addr;
      region.bound = true;
    }
    if (!path.leaders || point.leader || !i) point.leader = path.leaders++;
    path.stack_indices |= MemoryIndexMask(*point.operation);
    local[i] = path.graph.size();
    path.graph.push_back(std::move(point));
  }
  for (auto& [root, region] : regions) {
    if (!region.bound) return false;
    auto& path = *region.path;
    for (std::size_t i = 0; i < path.graph.size(); ++i) {
      auto& point = path.graph[i];
      if (!Branch(point.operation->op)) continue;
      point.target = local[point.target];
      path.has_backward_edge |= point.target <= i;
    }
  }
  for (const auto& site : sites) {
    auto& region = regions.at(groups.Root(index((site.offset - first) / 4)));
    plan.edges.emplace(site.call, CleanupEdge{region.path, base + site.offset});
  }
  return true;
}
}  // namespace abcd::native::detail
