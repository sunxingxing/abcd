// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "selection_dependencies.h"
#include "tree_checks.h"
namespace abcd::source {
struct SelectionDependencies::Index {
  std::vector<std::optional<std::size_t>> branches;
  std::vector<std::size_t> begin, end, sums, changed;
  std::vector<std::uint8_t> pending;
  Index(const analysis::ValueProgram& graph, std::span<const SelectionRegion> regions)
       {
    const auto count = regions.size();
    branches.resize(graph.ops.size()); begin.resize(count); end.resize(count);
    sums.resize(count + 1); changed.resize(count); changed.clear(); pending.resize(count);
    {
      std::vector<std::optional<std::size_t>> parents;
      std::vector<std::size_t> starts, cursor, children, stack;
      parents.resize(count); starts.resize(count + 1); cursor.resize(count);
      children.resize(count); stack.resize(count);
      for (std::size_t i = 0; i < count; ++i) { branches[regions[i].branch.value] = i; pending[i] = regions[i].prefix_parent.has_value(); }
      for (std::size_t i = 0; i < count; ++i) {
        const auto parent = regions[i].prefix_parent ? regions[i].prefix_parent : regions[i].parent;
        if (!parent) continue;
        RequireTree(parent->value < branches.size() && branches[parent->value].has_value(), TreeStructureError::kOwnership);
        parents[i] = *branches[parent->value]; ++starts[*parents[i] + 1];
      }
      for (std::size_t i = 0; i < count; ++i) { starts[i + 1] += starts[i]; cursor[i] = starts[i]; }
      for (std::size_t i = 0; i < count; ++i) { if (parents[i]) children[cursor[*parents[i]]++] = i; }
      std::size_t point = 0;
      for (std::size_t root = 0; root < count; ++root) {
        if (parents[root]) continue;
        std::size_t depth = 1; stack[0] = root; begin[root] = point++; cursor[root] = starts[root];
        while (depth) {
          const auto at = stack[depth - 1];
          if (cursor[at] == starts[at + 1]) { end[at] = point; --depth; continue; }
          const auto child = children[cursor[at]++]; begin[child] = point++; cursor[child] = starts[child]; stack[depth++] = child;
        }
      }
      RequireTree(point == count, TreeStructureError::kOwnership);
      for (std::size_t i = 0; i < count; ++i) { sums[begin[i] + 1] = pending[i]; }
      for (std::size_t p = 1; p < sums.size(); ++p) {
        const auto parent = p + (p & (~p + 1)); if (parent < sums.size()) sums[parent] += sums[p];
      }
    }
  }
  std::size_t At(analysis::OpId branch) const {
    RequireTree(branch.value < branches.size() && branches[branch.value].has_value(), TreeStructureError::kOwnership);
    return *branches[branch.value];
  }
  void Set(std::size_t at, bool value) {
    if (pending[at] == value) return;
    pending[at] = value;
    for (auto p = begin[at] + 1; p < sums.size(); p += p & (~p + 1)) {
      if (value) ++sums[p]; else { RequireTree(sums[p] != 0, TreeStructureError::kOwnership); --sums[p]; }
    }
  }
  std::size_t Sum(std::size_t at) const {
    std::size_t sum = 0;
    for (auto p = at; p; p -= p & (~p + 1)) { sum += sums[p]; }
    return sum;
  }
  bool PrefixesReady(analysis::OpId branch) const {
    const auto at = At(branch);
    const auto first_child = begin[at] + 1;
    return first_child == end[at] || Sum(end[at]) == Sum(first_child);
  }
  bool Ready(std::span<const SelectionRegion* const> route) {
    changed.clear();
    // Temporarily exclude exactly the members this complete route will seal.
    // Restore before returning; a failed candidate publishes no readiness.
    for (const auto* region : route) {
      const auto at = At(region->branch);
      if (pending[at]) { changed.push_back(at); Set(at, false); }
    }
    bool ready = true;
    for (const auto* region : route) {
      if (!PrefixesReady(region->branch)) ready = false;
    }
    for (const auto at : changed) { Set(at, true); }
    return ready;
  }
};
SelectionDependencies::SelectionDependencies(const analysis::ValueProgram& graph,
    std::span<const SelectionRegion> regions)  {
  index_ = std::make_unique<Index>(graph, regions);
}
SelectionDependencies::~SelectionDependencies() { index_.reset(); }
bool SelectionDependencies::Ready(std::span<const SelectionRegion* const> route) { return index_->Ready(route); }
bool SelectionDependencies::PrefixesReady(analysis::OpId parent) const { return index_->PrefixesReady(parent); }
void SelectionDependencies::Publish(const SelectionRegion& region) { index_->Set(index_->At(region.branch), false); }
}
