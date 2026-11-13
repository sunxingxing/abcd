#ifndef ABCD_SOURCE_SELECTION_SCOPE_H_
#define ABCD_SOURCE_SELECTION_SCOPE_H_
#include "logical_regions.h"
#include "tree_checks.h"
#include <algorithm>

namespace abcd::source {
// A verified selection forest view, indexed once independently of arena order.
// Containment is a source execution domain, not a CFG/block-shape condition.
struct SelectionScopeTree {
  std::vector<std::uint32_t> indices;
  std::vector<std::pair<std::size_t, std::size_t>> intervals;
  SelectionScopeTree(std::size_t operations, std::span<const SelectionRegion> regions,
                     TreeCheckBudget& budget, std::span<const std::optional<analysis::OpId>> parents = {}) {
    const auto Need=[](bool value){RequireTree(value,TreeStructureError::kOwnership);};
    Need(parents.empty() || parents.size() == regions.size());
    const auto parent_of = [&](std::size_t i) { return parents.empty() ? regions[i].parent : parents[i]; };
    budget.Array(indices, operations);
    budget.Array(intervals, regions.size());
    std::vector<std::optional<std::size_t>> children, siblings;
    budget.Array(children, regions.size()); budget.Array(siblings, regions.size());
    for (std::size_t i = 0; i < regions.size(); ++i) {
      budget.Step(); Need(regions[i].branch.value < indices.size() && !indices[regions[i].branch.value]);
      indices[regions[i].branch.value] = i + 1;
    }
    for (std::size_t i = 0; i < regions.size(); ++i) {
      budget.Step(); if (!parent_of(i)) continue;
      Need(parent_of(i)->value < indices.size());
      const auto parent = indices[parent_of(i)->value];
      // Discovery may retain a child whose parent is outside this candidate
      // view. It starts a local root; no ownership is inferred across the gap.
      if (!parent) continue;
      siblings[i] = children[parent - 1]; children[parent - 1] = i;
    }
    struct Frame { std::size_t region; std::optional<std::size_t> next; };
    std::vector<Frame> stack; budget.Array(stack, regions.size());
    std::size_t ordinal = 0;
    for (std::size_t i = 0; i < regions.size(); ++i) {
      budget.Step(); if (parent_of(i) && indices[parent_of(i)->value]) continue;
      std::size_t depth = 1; stack[0] = {i, children[i]};
      intervals[i].first = ordinal++;
      while (depth) {
        budget.Step(); auto& top = stack[depth - 1];
        if (top.next) {
          const auto child = *top.next; top.next = siblings[child];
          Need(depth < stack.size());
          intervals[child].first = ordinal++;
          stack[depth++] = {child, children[child]};
        } else { intervals[top.region].second = ordinal; --depth; }
      }
    }
    Need(ordinal == regions.size());
  }
};
using SelectionScopeOwner = std::pair<analysis::OpId, std::size_t>;
inline bool SelectionOwns(std::span<const SelectionScopeOwner> owners,
    analysis::OpId root, std::pair<std::size_t,std::size_t> interval, TreeCheckBudget& budget) {
  const auto found=std::lower_bound(owners.begin(),owners.end(),SelectionScopeOwner{root,interval.first},
      [&](const auto& a,const auto& b){budget.Step();return a<b;});
  return found!=owners.end() && found->first==root && found->second<interval.second;
}
}  // namespace abcd::source
#endif
