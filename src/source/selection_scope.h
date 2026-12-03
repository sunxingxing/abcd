#ifndef ABCD_SOURCE_SELECTION_SCOPE_H_
#define ABCD_SOURCE_SELECTION_SCOPE_H_
#include "logical_regions.h"
#include "tree_checks.h"
#include <algorithm>
#include <limits>
#include <variant>

namespace abcd::source {
using SelectionScopeOrdinal = std::uint32_t;
// A branch owns a decision position directly. Additional completed call
// prefixes agree with that owner or leave the position ambiguous.
class SelectionScopeClaim {
 public:
  void Assign(analysis::OpId owner) { claim_ = Encode(owner); }
  void Include(analysis::OpId owner) {
    const auto next = Encode(owner);
    if (claim_ == kMissing) claim_ = next;
    else if (claim_ != next) claim_ = kAmbiguous;
  }
  std::optional<analysis::OpId> Owner() const {
    if (claim_ < kFirstOwner) return {};
    return analysis::OpId{claim_ - kFirstOwner};
  }

 private:
  static constexpr std::uint32_t kMissing = 0, kAmbiguous = 1, kFirstOwner = 2;
  static std::uint32_t Encode(analysis::OpId owner) {
    RequireTree(owner.value <= std::numeric_limits<std::uint32_t>::max() - kFirstOwner,
        TreeStructureError::kOwnership);
    return owner.value + kFirstOwner;
  }
  std::uint32_t claim_ = kMissing;
};
struct SelectionScopeParent {
  std::optional<analysis::OpId> branch;
  bool completed_call = false;
};
struct SelectionScopeInterval {
  SelectionScopeOrdinal begin = 0, end = 0;
  std::optional<SelectionScopeOrdinal> call_prefix;
  bool operator==(const SelectionScopeInterval&) const = default;
};
// A verified selection forest view, indexed once independently of arena order.
// Containment is a source execution domain, not a CFG/block-shape condition.
struct SelectionScopeTree {
  std::vector<std::uint32_t> indices;
  std::vector<SelectionScopeInterval> intervals;
  SelectionScopeTree(std::size_t operations, std::span<const SelectionRegion> regions,
                     TreeCheckBudget& budget, std::span<const SelectionScopeParent> parents = {}) {
    const auto Need=[](bool value){RequireTree(value,TreeStructureError::kOwnership);};
    Need(parents.empty() || parents.size() == regions.size());
    Need(regions.size() <= std::numeric_limits<SelectionScopeOrdinal>::max());
    const auto parent_of = [&](std::size_t i) { return parents.empty() ? regions[i].parent : parents[i].branch; };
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
    SelectionScopeOrdinal ordinal = 0;
    for (std::size_t i = 0; i < regions.size(); ++i) {
      budget.Step(); if (parent_of(i) && indices[parent_of(i)->value]) continue;
      std::size_t depth = 1; stack[0] = {i, children[i]};
      intervals[i].begin = ordinal++;
      while (depth) {
        budget.Step(); auto& top = stack[depth - 1];
        if (top.next) {
          const auto child = *top.next; top.next = siblings[child];
          Need(depth < stack.size());
          auto& interval = intervals[child];
          interval.begin = ordinal++;
          const auto& parent = intervals[top.region];
          interval.call_prefix = !parents.empty() && parents[child].completed_call
              ? std::optional{parent.begin} : parent.call_prefix;
          stack[depth++] = {child, children[child]};
        } else { intervals[top.region].end = ordinal; --depth; }
      }
    }
    Need(ordinal == regions.size());
  }
};
// Both an operation and an exact incoming Phi observation have a source
// enclosure. An edge alone cannot distinguish the Phi values it carries.
using SelectionScopeRead = std::variant<analysis::OpId, std::pair<analysis::ValueId, analysis::EdgeId>>;
struct SelectionScopeOwner {
  SelectionScopeRead read;
  // Phi observations enter closure only through the checked call prefix.
  // The original argument scope stays available for after-join reads.
  std::optional<SelectionScopeOrdinal> owner;
  SelectionScopeOrdinal argument = 0;
  auto operator<=>(const SelectionScopeOwner&) const = default;
};
inline bool SelectionOwns(std::span<const SelectionScopeOwner> owners,
    const SelectionScopeRead& read, const SelectionScopeInterval& interval, TreeCheckBudget& budget) {
  const auto found = std::lower_bound(owners.begin(), owners.end(), SelectionScopeOwner{read, interval.begin},
      [&](const auto& a, const auto& b) { budget.Step(); return a < b; });
  return found != owners.end() && found->read == read && found->owner && *found->owner < interval.end;
}
}  // namespace abcd::source
#endif
