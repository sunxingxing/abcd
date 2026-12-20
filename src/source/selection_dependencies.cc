// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "selection_dependencies.h"
#include "tree_checks.h"
#include <algorithm>

namespace abcd::source {
SelectionForest::SelectionForest(const analysis::ValueProgram& graph,
    std::span<const SelectionRegion> regions, PhaseArena& storage)
    : regions_(regions), branches_(&storage), order_(&storage), intervals_(&storage) {
  const auto count = regions.size();
  if (!count) return;
  branches_.resize(graph.ops.size());
  order_.reserve(count);
  intervals_.resize(count);
  PhaseArena temporary;
  std::pmr::vector<std::size_t> starts(count + 1, &temporary);
  for (std::size_t i = 0; i < count; ++i) {
    const auto branch = regions[i].branch.value;
    RequireTree(branch < branches_.size(), TreeStructureError::kOwnership);
    branches_[branch] = i;
    has_prefix_ |= regions[i].prefix_parent.has_value();
  }
  const auto parent = [&](const SelectionRegion& region) -> std::optional<std::size_t> {
    const auto id = region.prefix_parent ? region.prefix_parent : region.parent;
    if (!id) return {};
    RequireTree(id->value < branches_.size() && branches_[id->value].has_value(),
                TreeStructureError::kOwnership);
    return branches_[id->value];
  };
  for (const auto& region : regions)
    if (const auto p = parent(region)) ++starts[*p + 1];
  for (std::size_t i = 0; i < count; ++i) starts[i + 1] += starts[i];
  std::pmr::vector<std::size_t> children(starts.back(), &temporary);
  std::pmr::vector<std::size_t> cursor(starts.begin(), starts.end() - 1, &temporary);
  for (std::size_t i = 0; i < count; ++i)
    if (const auto p = parent(regions[i])) children[cursor[*p]++] = i;

  // The same DFS supplies subtree intervals for prefix readiness and the
  // root/depth keys for evaluation. Independent roots follow bytecode order.
  struct Rank { analysis::OpId root; std::size_t depth; };
  std::pmr::vector<Rank> ranks(count, &temporary);
  std::pmr::vector<std::size_t> stack(&temporary);
  stack.reserve(count);
  const auto enter = [&](std::size_t i, analysis::OpId root) {
    ranks[i] = {root, stack.size()};
    intervals_[i].begin = order_.size();
    order_.push_back(i);
    cursor[i] = starts[i];
    stack.push_back(i);
  };
  for (std::size_t root = 0; root < count; ++root) {
    if (parent(regions[root])) continue;
    enter(root, regions[root].branch);
    while (!stack.empty()) {
      const auto at = stack.back();
      if (cursor[at] == starts[at + 1]) {
        intervals_[at].end = order_.size();
        stack.pop_back();
      } else {
        enter(children[cursor[at]++], regions[root].branch);
      }
    }
  }
  RequireTree(order_.size() == count, TreeStructureError::kOwnership);
  const auto earlier = [&](std::size_t a, std::size_t b) {
    if (ranks[a].root != ranks[b].root) return ranks[a].root < ranks[b].root;
    if (ranks[a].depth != ranks[b].depth) return ranks[a].depth > ranks[b].depth;
    return regions[a].branch < regions[b].branch;
  };
  if (!std::is_sorted(order_.begin(), order_.end(), earlier))
    std::sort(order_.begin(), order_.end(), earlier);
}

SelectionDependencies::SelectionDependencies(const analysis::ValueProgram& graph,
    std::span<const SelectionRegion> regions) : forest_(graph, regions, scratch_) {
  if (!forest_.has_prefix_) return;
  sums_.resize(regions.size() + 1);
  pending_.reserve(regions.size());
  for (std::size_t i = 0; i < regions.size(); ++i) {
    pending_.push_back(regions[i].prefix_parent.has_value());
    sums_[forest_.intervals_[i].begin + 1] = pending_.back();
  }
  for (std::size_t p = 1; p < sums_.size(); ++p) {
    const auto parent = p + (p & (~p + 1));
    if (parent < sums_.size()) sums_[parent] += sums_[p];
  }
}

std::size_t SelectionDependencies::At(analysis::OpId branch) const {
  RequireTree(branch.value < forest_.branches_.size() && forest_.branches_[branch.value].has_value(),
              TreeStructureError::kOwnership);
  return *forest_.branches_[branch.value];
}
void SelectionDependencies::Set(std::size_t at, bool value) {
  if (pending_.empty() || pending_[at] == static_cast<std::uint8_t>(value)) return;
  pending_[at] = value;
  for (auto p = forest_.intervals_[at].begin + 1; p < sums_.size(); p += p & (~p + 1)) {
    if (value) ++sums_[p];
    else { RequireTree(sums_[p] != 0, TreeStructureError::kOwnership); --sums_[p]; }
  }
}
std::size_t SelectionDependencies::Sum(std::size_t at) const {
  std::size_t sum = 0;
  for (auto p = at; p; p -= p & (~p + 1)) sum += sums_[p];
  return sum;
}
bool SelectionDependencies::PrefixesReady(analysis::OpId branch) const {
  const auto [begin, end] = forest_.intervals_[At(branch)];
  return pending_.empty() || begin + 1 == end || Sum(end) == Sum(begin + 1);
}
bool SelectionDependencies::Ready(std::span<const SelectionRegion* const> route) {
  // Resolve the whole route before changing a bit. A rejected branch or
  // allocation failure must not strand any previously suspended prefix.
  changed_.clear();
  for (const auto* region : route) {
    const auto at = At(region->branch);
    if (!pending_.empty() && pending_[at]) changed_.push_back(at);
  }
  if (pending_.empty()) return true;
  for (const auto at : changed_) Set(at, false);
  bool ready = true;
  for (const auto* region : route) {
    if (!PrefixesReady(region->branch)) ready = false;
  }
  for (const auto at : changed_) Set(at, true);
  return ready;
}
void SelectionDependencies::Publish(const SelectionRegion& region) { Set(At(region.branch), false); }
}  // namespace abcd::source
