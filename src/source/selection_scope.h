// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SELECTION_SCOPE_H_
#define ABCD_SOURCE_SELECTION_SCOPE_H_
#include "evaluation_plan.h"
#include "logical_regions.h"
#include "tree_checks.h"
#include <algorithm>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <variant>

namespace abcd::source {
// An enclosing property read would install its catch prefix before the
// selected argument. The invocation installs a separate snapshot after
// that argument. Keep the call at its commit and replay both owners.
inline bool RetainSelectedBase(const analysis::ValueProgram& graph, EvaluationPlan& plan,
                               PhaseSelectionOperand& selection) {
  const auto* reference = selection.StagedCall();
  if (!reference || selection.execution == reference->call || !selection.ancestors.empty() ||
      plan.result_saved || plan.exception_stage_domain != ExceptionStageDomain::kUniform) return false;
  auto& call = plan.operations[reference->call.value];
  if (call.kind != EvaluationKind::kInline || !call.consumer) return false;
  const auto& use = graph.uses[call.consumer->value];
  const auto* owner = std::get_if<analysis::OpId>(&use.owner);
  if (use.role != analysis::OperandRole::kBase || !owner ||
      !std::holds_alternative<analysis::ValueNamedRead>(graph.ops[owner->value].operation)) return false;
  selection.execution = reference->call;
  call = {EvaluationKind::kRoot, {}, TemporaryReason::kCrossRegionValue};
  return true;
}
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
// The branch sequence is borrowed for the checked recovery scope. A caller
// keeps that sequence fixed while its ordinal index and forests consume it.
class SelectionScopeIndex {
 public:
  SelectionScopeIndex(std::size_t operations, std::span<const SelectionRegion> regions)
      : regions_(regions) {
    RequireTree(regions.size() <= std::numeric_limits<SelectionScopeOrdinal>::max(), TreeStructureError::kOwnership);
    ranks_.resize(operations);
    for (std::size_t i = 0; i < regions.size(); ++i) {
      const auto branch = regions[i].branch.value;
      RequireTree(branch < ranks_.size() && !ranks_[branch], TreeStructureError::kOwnership);
      ranks_[branch] = static_cast<SelectionScopeOrdinal>(i + 1);
    }
  }
  [[nodiscard]] std::optional<SelectionScopeOrdinal> Find(analysis::OpId branch) const {
    if (branch.value >= ranks_.size() || !ranks_[branch.value]) return {};
    return ranks_[branch.value] - 1;
  }
  [[nodiscard]] SelectionScopeOrdinal At(analysis::OpId branch) const {
    const auto ordinal = Find(branch);
    RequireTree(ordinal.has_value(), TreeStructureError::kOwnership);
    return *ordinal;
  }
  [[nodiscard]] std::span<const SelectionRegion> Regions() const { return regions_; }
  [[nodiscard]] std::size_t Operations() const { return ranks_.size(); }

 private:
  std::span<const SelectionRegion> regions_;
  std::vector<SelectionScopeOrdinal> ranks_;
};
// A verified selection forest view, indexed once independently of arena order.
// Containment is a source execution domain, not a CFG/block-shape condition.
struct SelectionScopeTree {
  std::vector<SelectionScopeInterval> intervals;
  SelectionScopeTree(std::size_t operations, std::span<const SelectionRegion> regions,
                     std::span<const SelectionScopeParent> parents = {}) {
    RequireTree(parents.empty() || parents.size() == regions.size(), TreeStructureError::kOwnership);
    owned_.emplace(operations, regions);
    Build(*owned_, parents);
  }
  SelectionScopeTree(std::reference_wrapper<const SelectionScopeIndex> index,
                     std::span<const SelectionScopeParent> parents = {})
      : borrowed_(&index.get()) {
    RequireTree(parents.empty() || parents.size() == borrowed_->Regions().size(), TreeStructureError::kOwnership);
    Build(*borrowed_, parents);
  }
  [[nodiscard]] const SelectionScopeIndex& Index() const { return borrowed_ ? *borrowed_ : *owned_; }
  [[nodiscard]] bool UsesProjectedParents() const { return projected_parents_; }

 private:
  void Build(const SelectionScopeIndex& index, std::span<const SelectionScopeParent> parents) {
    const auto Need=[](bool value){RequireTree(value,TreeStructureError::kOwnership);};
    const auto regions = index.Regions();
    projected_parents_ = !parents.empty();
    const auto parent_of = [&](std::size_t i) { return parents.empty() ? regions[i].parent : parents[i].branch; };
    intervals.resize(regions.size());
    std::vector<std::optional<std::size_t>> children, siblings;
    children.resize(regions.size()); siblings.resize(regions.size());
    for (std::size_t i = 0; i < regions.size(); ++i) {
      const auto branch = parent_of(i);
      if (!branch) continue;
      Need(branch->value < index.Operations());
      const auto parent = index.Find(*branch);
      // Discovery may retain a child whose parent is outside this candidate
      // view. It starts a local root; no ownership is inferred across the gap.
      if (!parent) continue;
      siblings[i] = children[*parent]; children[*parent] = i;
    }
    struct Frame { std::size_t region; std::optional<std::size_t> next; };
    std::vector<Frame> stack; stack.resize(regions.size());
    SelectionScopeOrdinal ordinal = 0;
    for (std::size_t i = 0; i < regions.size(); ++i) {
      const auto parent = parent_of(i);
      if (parent && index.Find(*parent)) continue;
      std::size_t depth = 1; stack[0] = {i, children[i]};
      intervals[i].begin = ordinal++;
      while (depth) {
        auto& top = stack[depth - 1];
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
  std::optional<SelectionScopeIndex> owned_;
  const SelectionScopeIndex* borrowed_ = nullptr;
  bool projected_parents_ = false;
};
// Both an operation and an exact incoming Phi observation have a source
// enclosure. An edge alone cannot distinguish the Phi values it carries.
using SelectionScopeRead = std::variant<analysis::OpId, std::pair<analysis::ValueId, analysis::EdgeId>>;
struct SelectionScopeOwner {
  SelectionScopeRead read;
  // A selected arm owns its exact Phi observation. If a checked call prefix
  // encloses the arm's evaluation, it can own the read on the arm's behalf.
  // The original argument scope stays available for after-join reads.
  std::optional<SelectionScopeOrdinal> owner;
  SelectionScopeOrdinal argument = 0;
  // An enclosing arm may own a reference read without participating in
  // this publication group. Such a read cannot prove a later input.
  [[nodiscard]] std::optional<analysis::UseId> ArgumentInput(
      std::span<const std::optional<analysis::UseId>> inputs) const {
    return inputs[argument];
  }
  auto operator<=>(const SelectionScopeOwner&) const = default;
};
inline bool SelectionOwns(std::span<const SelectionScopeOwner> owners,
    const SelectionScopeRead& read, const SelectionScopeInterval& interval) {
  const auto found = std::lower_bound(owners.begin(), owners.end(), SelectionScopeOwner{read, interval.begin},
      [&](const auto& a, const auto& b) { return a < b; });
  return found != owners.end() && found->read == read && found->owner && *found->owner < interval.end;
}
}  // namespace abcd::source
#endif
