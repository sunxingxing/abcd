// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "selection_construction.h"
#include "evaluation_plan.h"
#include "tree_checks.h"
namespace abcd::source {
void BindConstructionPrefixes(const analysis::ValueProgram& graph, const ControlPlan& control,
    std::span<SelectionRegion> regions, TreeCheckBudget& budget) {
  using namespace analysis;
  bool found = false;
  for (const auto& region : regions) { budget.Step(); found |= !region.constructions.empty(); }
  if (!found) return;
  const auto retained = budget.ActiveBytes();
  std::size_t scratch = 0;
  {
  enum class Child : std::uint8_t { kNext, kTaken, kFallthrough, kDecision, kDone };
  struct Frame { ControlId node; std::optional<OpId> owner; Child child = Child::kNext; };
  std::vector<std::optional<OpId>> owners;
  std::vector<std::optional<std::size_t>> branches;
  std::vector<std::uint8_t> visited;
  std::vector<Frame> stack;
  std::vector<std::pair<std::size_t, OpId>> prefixes;
  std::vector<std::size_t> counts, cursors;
  budget.Array(owners, control.nodes.size()); budget.Array(branches, graph.ops.size());
  budget.Array(visited, control.nodes.size()); budget.Array(stack, control.nodes.size());
  budget.Array(prefixes, regions.size()); budget.Array(counts, regions.size()); budget.Array(cursors, regions.size());
  scratch = budget.ActiveBytes() - retained;
  for (std::size_t i = 0; i < regions.size(); ++i) {
    budget.Step(); const auto& region = regions[i]; branches[region.branch.value] = i;
    for (const auto& arm : region.constructions) {
      budget.Step(); auto& owner = owners[arm.control.value];
      RequireTree(!owner || owner == region.branch, TreeStructureError::kOwnership); owner = region.branch;
    }
  }
  std::size_t count = 0;
  // Checked control ownership supplies disjoint children. Visit the method
  // entry before detached loop bodies; numeric arena order is not ancestry.
  const auto visit = [&](ControlId root) {
    if (visited[root.value]) return;
    std::size_t depth = 1; stack[0] = {root, {}};
    while (depth) {
      budget.Step(); auto& frame = stack[depth - 1]; const auto& node = control.nodes[frame.node.value];
      if (frame.child == Child::kNext) {
        RequireTree(!visited[frame.node.value], TreeStructureError::kOwnership);
        visited[frame.node.value] = 1;
        if (owners[frame.node.value]) frame.owner = owners[frame.node.value];
        const auto& block = graph.blocks[node.block.value];
        if (std::holds_alternative<std::monostate>(node.synthetic) && block.op_count) {
          const OpId branch{block.first_op.value + block.op_count - 1};
          if (frame.owner && branches[branch.value] && frame.owner != branch) {
            auto& region = regions[*branches[branch.value]];
            if (!region.parent && !region.prefix_parent) {
              RequireTree(branches[frame.owner->value].has_value(), TreeStructureError::kOwnership);
              const auto owner = *branches[frame.owner->value];
              region.prefix_parent = frame.owner; prefixes[count++] = {owner, branch}; ++counts[owner];
            }
          }
        }
      }
      std::optional<ControlId> child;
      switch (frame.child) {
        case Child::kNext: child = node.next; frame.child = Child::kTaken; break;
        case Child::kTaken: child = node.arms ? node.arms->taken : std::nullopt; frame.child = Child::kFallthrough; break;
        case Child::kFallthrough: child = node.arms ? node.arms->fallthrough : std::nullopt; frame.child = Child::kDecision; break;
        case Child::kDecision: child = node.decision ? std::optional{node.decision->evaluate} : std::nullopt; frame.child = Child::kDone; break;
        case Child::kDone: --depth; continue;
      }
      if (!child || visited[child->value]) continue;
      const auto owner = frame.owner; stack[depth++] = {*child, owner};
    }
  };
  visit(control.entry);
  for (std::size_t i = 0; i < control.nodes.size(); ++i) { budget.Step(); visit(ControlId{static_cast<std::uint32_t>(i)}); }
  for (std::size_t i = 0; i < regions.size(); ++i) {
    budget.Step(); if (!counts[i]) continue;
    auto& target = regions[i].arm_prefixes; cursors[i] = target.size();
    const auto released = target.capacity() * sizeof(OpId);
    {
      std::vector<OpId> replacement; budget.Array(replacement, target.size() + counts[i]);
      budget.Step(target.size()); std::copy(target.begin(), target.end(), replacement.begin()); target.swap(replacement);
    }
    budget.Release(released);
  }
  for (std::size_t i = 0; i < count; ++i) {
    budget.Step(); const auto [owner, branch] = prefixes[i]; regions[owner].arm_prefixes[cursors[owner]++] = branch;
  }
  }
  budget.Release(scratch);
}
std::vector<std::optional<analysis::ValueId>> IndexOwnedSelectionBranches(
    const EvaluationPlan& plan, std::span<const SelectionRegion> regions, TreeCheckBudget& budget) {
  std::vector<std::optional<analysis::ValueId>> owned;
  budget.Array(owned, plan.operations.size());
  // Discovery stores contained decisions before their owner. A same-phi child
  // has no separate value-map entry, but its parent still executes its arms.
  for (std::size_t i = regions.size(); i-- > 0;) {
    budget.Step();
    const auto& region = regions[i];
    const bool direct = plan.logical_values[region.merged.value] == region.branch &&
        plan.operations[region.branch.value].kind == EvaluationKind::kLogicalValue;
    if (direct || (region.parent && owned[region.parent->value] == region.merged))
      owned[region.branch.value] = region.merged;
  }
  return owned;
}
}
