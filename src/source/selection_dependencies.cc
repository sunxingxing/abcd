// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "selection_dependencies.h"
#include "tree_checks.h"
namespace abcd::source {
struct SelectionDependencies::Index {
  TreeCheckBudget& budget;
  std::vector<std::optional<std::size_t>> branches;
  std::vector<std::size_t> begin, end, sums, changed;
  std::vector<std::uint8_t> pending;
  Index(const analysis::ValueProgram& graph, std::span<const SelectionRegion> regions, TreeCheckBudget& budget)
      : budget(budget) {
    const auto count = regions.size();
    budget.Array(branches, graph.ops.size()); budget.Array(begin, count); budget.Array(end, count);
    budget.Array(sums, count + 1); budget.Array(changed, count); changed.clear(); budget.Array(pending, count);
    const auto retained = budget.ActiveBytes();
    {
      std::vector<std::optional<std::size_t>> parents;
      std::vector<std::size_t> starts, cursor, children, stack;
      budget.Array(parents, count); budget.Array(starts, count + 1); budget.Array(cursor, count);
      budget.Array(children, count); budget.Array(stack, count);
      for (std::size_t i = 0; i < count; ++i) { budget.Step(); branches[regions[i].branch.value] = i; pending[i] = regions[i].prefix_parent.has_value(); }
      for (std::size_t i = 0; i < count; ++i) {
        budget.Step(); const auto parent = regions[i].prefix_parent ? regions[i].prefix_parent : regions[i].parent;
        if (!parent) continue;
        RequireTree(parent->value < branches.size() && branches[parent->value].has_value(), TreeStructureError::kOwnership);
        parents[i] = *branches[parent->value]; ++starts[*parents[i] + 1];
      }
      for (std::size_t i = 0; i < count; ++i) { budget.Step(); starts[i + 1] += starts[i]; cursor[i] = starts[i]; }
      for (std::size_t i = 0; i < count; ++i) { budget.Step(); if (parents[i]) children[cursor[*parents[i]]++] = i; }
      std::size_t point = 0;
      for (std::size_t root = 0; root < count; ++root) {
        budget.Step(); if (parents[root]) continue;
        std::size_t depth = 1; stack[0] = root; begin[root] = point++; cursor[root] = starts[root];
        while (depth) {
          budget.Step(); const auto at = stack[depth - 1];
          if (cursor[at] == starts[at + 1]) { end[at] = point; --depth; continue; }
          const auto child = children[cursor[at]++]; begin[child] = point++; cursor[child] = starts[child]; stack[depth++] = child;
        }
      }
      RequireTree(point == count, TreeStructureError::kOwnership);
      for (std::size_t i = 0; i < count; ++i) { budget.Step(); sums[begin[i] + 1] = pending[i]; }
      for (std::size_t p = 1; p < sums.size(); ++p) {
        budget.Step(); const auto parent = p + (p & (~p + 1)); if (parent < sums.size()) sums[parent] += sums[p];
      }
    }
    budget.Release(budget.ActiveBytes() - retained);
  }
  std::size_t At(analysis::OpId branch) const {
    RequireTree(branch.value < branches.size() && branches[branch.value].has_value(), TreeStructureError::kOwnership);
    return *branches[branch.value];
  }
  void Set(std::size_t at, bool value) {
    budget.Step(); if (pending[at] == value) return;
    pending[at] = value;
    for (auto p = begin[at] + 1; p < sums.size(); p += p & (~p + 1)) {
      budget.Step(); if (value) ++sums[p]; else { RequireTree(sums[p] != 0, TreeStructureError::kOwnership); --sums[p]; }
    }
  }
  std::size_t Sum(std::size_t at) const {
    std::size_t sum = 0;
    for (auto p = at; p; p -= p & (~p + 1)) { budget.Step(); sum += sums[p]; }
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
      budget.Step(); const auto at = At(region->branch);
      if (pending[at]) { changed.push_back(at); Set(at, false); }
    }
    bool ready = true;
    for (const auto* region : route) {
      budget.Step();
      if (!PrefixesReady(region->branch)) ready = false;
    }
    for (const auto at : changed) { budget.Step(); Set(at, true); }
    return ready;
  }
};
SelectionDependencies::SelectionDependencies(const analysis::ValueProgram& graph,
    std::span<const SelectionRegion> regions, TreeCheckBudget& budget) : budget_(budget) {
  const auto retained = budget.ActiveBytes(); budget.Admit(1, sizeof(Index));
  index_ = std::make_unique<Index>(graph, regions, budget); bytes_ = budget.ActiveBytes() - retained;
}
SelectionDependencies::~SelectionDependencies() { index_.reset(); budget_.Release(bytes_); }
bool SelectionDependencies::Ready(std::span<const SelectionRegion* const> route) { return index_->Ready(route); }
bool SelectionDependencies::PrefixesReady(analysis::OpId parent) const { return index_->PrefixesReady(parent); }
void SelectionDependencies::Publish(const SelectionRegion& region) { index_->Set(index_->At(region.branch), false); }
}
