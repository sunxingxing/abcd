// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "construction_dependencies.h"
#include "evaluation_aliases.h"
#include "evaluation_liveness.h"
#include "evaluation_plan.h"
#include "module_evaluation.h"
#include "phi_copy_checks.h"
#include "selection_arm_coverage.h"
#include "tree_checks.h"
#include "../analysis/value_flow.h"
namespace abcd::source {
namespace {
using namespace analysis;
using Node = std::variant<OpId, ValueId>;
enum class Visit : std::uint8_t { kUnseen, kActive, kDone };
enum class Role : std::uint8_t {
  kIgnored, kOperation, kControl, kModuleGuard, kAllocation, kField, kPhi, kOwnedEffect
};
bool ControlOnly(const ValueOp& op) {
  return op.normal == LanguageEffect::kNone && op.before_throw == LanguageEffect::kNone &&
      op.exceptional == ExceptionalCompletion::kImpossible &&
      (std::holds_alternative<ValueNop>(op.operation) || std::holds_alternative<ValueJump>(op.operation) ||
       std::holds_alternative<ValueBranch>(op.operation));
}
}
struct ConstructionDependencies::Impl {
  const ValueProgram& graph;
  const EvaluationPlan& plan;
  const ClosedPureOperands closed;
  TreeCheckBudget& budget;
  DominatorTree dominators;
  struct Events { std::size_t count = 0; std::optional<std::size_t> first, last; };
  std::vector<std::optional<Node>> parents;
  std::vector<Role> roles;
  std::vector<std::uint8_t> expression, invalid, bad;
  std::vector<Events> events;
  std::vector<std::size_t> begin, end, fenwick, prefix, arm_credits;
  std::vector<std::uint32_t> incoming;
  struct ConstructionGroup { std::size_t first = 0, count = 0; bool covered = true; };
  std::vector<ConstructionGroup> groups;
  std::vector<std::size_t> group_for_branch;
  std::vector<ConstructionDependencies::Arm> required_arms;
  std::size_t Slot(const Node& node) const {
    if (const auto* op = std::get_if<OpId>(&node)) return op->value;
    return graph.ops.size() + std::get<ValueId>(node).value;
  }
  bool Inside(std::size_t root, std::size_t child) const {
    return begin[root] <= begin[child] && begin[child] < end[root];
  }
  bool Native(std::size_t at) const {
    if (invalid[at]) return false;
    switch (roles[at]) {
      case Role::kIgnored: case Role::kControl: case Role::kModuleGuard: return true;
      // The checked prefix executes at its owner. That subtree must still
      // satisfy its own placement and selection requirements.
      case Role::kOwnedEffect: return true;
      case Role::kField: return plan.operations[at].kind == EvaluationKind::kInitializer;
      case Role::kPhi: {
        const auto value = at - graph.ops.size();
        if (plan.logical_values.empty() || !plan.logical_values[value]) return false;
        const auto& owner = plan.operations[plan.logical_values[value]->value];
        if (owner.kind != EvaluationKind::kLogicalValue || !owner.consumer) return false;
        const auto consumer = graph.uses[owner.consumer->value].owner;
        // A jointly tested-and-kept phi is evaluated at its proved predicate;
        // that occurrence belongs to the unchanged keep phi's subtree.
        return !parents[at] || consumer == *parents[at] ||
            (std::holds_alternative<ValueId>(*parents[at]) && Inside(Slot(*parents[at]), Slot(consumer)));
      }
      case Role::kAllocation:
        if (plan.operations[at].kind != EvaluationKind::kInline && plan.operations[at].kind != EvaluationKind::kPhiInput &&
            plan.operations[at].kind != EvaluationKind::kNestedLiteral) return false;
        if (!expression[at] && (plan.logical_objects.empty() || !plan.logical_objects[at])) return false;
        break;
      case Role::kOperation: break;
    }
    const auto& placement = plan.operations[at];
    // The ordinary publisher will place this dependency-free operand at its
    // sole original use. Readiness only borrows that checked occurrence.
    if (roles[at] == Role::kOperation && placement.kind == EvaluationKind::kRoot && parents[at]) {
      const auto use = closed.Use(graph, plan, OpId{static_cast<std::uint32_t>(at)});
      return use && graph.uses[use->value].owner == *parents[at];
    }
    switch (placement.kind) {
      case EvaluationKind::kInline: case EvaluationKind::kPhiInput:
      case EvaluationKind::kNestedLiteral: case EvaluationKind::kLogicalLeft:
      case EvaluationKind::kPredicateSnapshot: break;
      default: return false;
    }
    if (!placement.consumer) return false;
    const auto owner = graph.uses[placement.consumer->value].owner;
    if (!parents[at] || owner == *parents[at]) return true;
    // A native tested-and-kept value is evaluated at its predicate occurrence;
    // the candidate's unique keep phi owns that same expression, not a replay.
    return (placement.kind == EvaluationKind::kPredicateSnapshot || placement.kind == EvaluationKind::kLogicalLeft) &&
        std::holds_alternative<ValueId>(*parents[at]) && Inside(Slot(*parents[at]), Slot(owner));
  }
  void SetPending(std::size_t at, bool next) {
    budget.Step(); if (next == static_cast<bool>(bad[at])) return;
    bad[at] = next;
    for (auto p = begin[at] + 1; p < fenwick.size(); p += p & (~p + 1)) {
      budget.Step(); if (next) ++fenwick[p]; else { RequireTree(fenwick[p] != 0, TreeStructureError::kOwnership); --fenwick[p]; }
    }
  }
  void Refresh(std::size_t at) { SetPending(at, !Native(at)); }
  std::size_t Sum(std::size_t at) const {
    std::size_t sum = 0;
    for (auto p = at; p; p -= p & (~p + 1)) { budget.Step(); sum += fenwick[p]; }
    return sum;
  }
  Impl(const ValueProgram& graph, const EvaluationPlan& plan, std::span<const SelectionRegion> regions, const ClosedPureOperands& closed,
      TreeCheckBudget& budget, std::span<const JointSelectionUse> joints,
      std::span<const std::optional<OpId>> module_peers) : graph(graph), plan(plan), closed(closed), budget(budget) {
    RequireTree(graph.phases.empty(), TreeStructureError::kOwnership);
    RequireTree(module_peers.empty() || module_peers.size() == graph.ops.size(), TreeStructureError::kOwnership);
    RequireTree(closed.visible.size() == graph.ops.size() && closed.pinned.size() == graph.ops.size(),
        TreeStructureError::kOwnership);
    auto flow = VerifyValueFlow(graph, budget.Remaining());
    if (const auto* error = std::get_if<ValueAvailabilityError>(&flow)) {
      if (*error == ValueAvailabilityError::kResourceLimit) throw TreeStructureError::kResourceLimit;
      if (*error == ValueAvailabilityError::kWorkLimit) throw TreeStructureError::kWorkLimit;
      throw TreeStructureError::kOwnership;
    }
    std::visit([&](auto& checked) {
      using T = std::decay_t<decltype(checked)>;
      if constexpr (!std::is_same_v<T, ValueAvailabilityError>) {
        budget.Admit(checked.allocated_bytes, 1); budget.Step(checked.work); dominators = std::move(checked.dominators);
      }
    }, flow);
    const auto count = graph.ops.size() + graph.values.size();
    budget.Array(parents, count); budget.Array(roles, count); budget.Array(expression, graph.ops.size());
    budget.Array(invalid, count); budget.Array(bad, count); budget.Array(events, count);
    budget.Array(begin, count); budget.Array(end, count); budget.Array(fenwick, count + 1);
    budget.Array(prefix, graph.blocks.size() + 2); budget.Array(incoming, graph.blocks.size());
    const auto retained = budget.ActiveBytes();
    {
      std::vector<std::optional<OpId>> fields;
      std::vector<std::optional<UseId>> sole;
      std::vector<std::optional<ValueId>> keep;
      std::vector<std::uint8_t> multiple, multiple_keeps;
      std::vector<Visit> state;
      std::vector<std::optional<WorkBlockId>> scopes;
      std::vector<std::size_t> path, order, starts, children, cursor;
      budget.Array(fields, graph.ops.size()); budget.Array(sole, graph.values.size()); budget.Array(keep, graph.values.size());
      budget.Array(multiple, graph.values.size()); budget.Array(multiple_keeps, graph.values.size());
      budget.Array(state, count); budget.Array(scopes, count); budget.Array(path, count); budget.Array(order, count);
      budget.Array(starts, count + 1); budget.Array(children, count); budget.Array(cursor, count);
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        budget.Step(); const auto& op = graph.ops[i]; const auto kind = plan.operations[i].kind;
        if (op.life != ValueLife::kLive || kind == EvaluationKind::kAlias || kind == EvaluationKind::kElidedPure) continue;
        if (kind == EvaluationKind::kCellGuard && plan.cells &&
            IsInitializedCellGuard(graph, *plan.cells, OpId{static_cast<std::uint32_t>(i)})) continue;
        roles[i] = ControlOnly(op) ? Role::kControl : Role::kOperation;
        if (roles[i] == Role::kOperation) {
          const auto point = dominators.nodes[op.block.value].begin;
          events[i] = {1, point, point}; ++prefix[point + 1];
        }
        // Keep the paired guard's original event under the verified module read.
        if (kind == EvaluationKind::kModuleGuard && !module_peers.empty() && module_peers[i]) {
          roles[i] = Role::kModuleGuard;
          parents[i] = *module_peers[i];
        }
      }
      if (plan.literals) for (const auto& object : plan.literals->objects) {
        budget.Step(); roles[object.allocation.value] = Role::kAllocation;
        expression[object.allocation.value] = object.form == LiteralForm::kExpression;
        for (std::size_t d = 0; d < object.count; ++d) {
          budget.Step(); const auto field = plan.literals->definitions[object.first + d];
          fields[field.value] = object.allocation; parents[field.value] = object.allocation; roles[field.value] = Role::kField;
        }
      }
      for (const auto& region : regions) for (const auto& arm : region.constructions) {
        budget.Step(); scopes[arm.producer.value] = graph.edges[arm.entry.value].target;
      }
      const auto owned_base = [&](UseId id, OpId allocation) {
        const auto* field = std::get_if<OpId>(&graph.uses[id.value].owner);
        return field && fields[field->value] == allocation && id == graph.ops[field->value].first_use;
      };
      for (std::size_t i = 0; i < graph.uses.size(); ++i) {
        budget.Step(); const auto& use = graph.uses[i];
        if (use.life != ValueLife::kLive || IsIdentityPhiInput(plan, use)) continue;
        const auto* owner = std::get_if<OpId>(&use.owner);
        if (owner && (roles[owner->value] == Role::kIgnored || roles[owner->value] == Role::kModuleGuard)) continue;
        const auto operand = ResolveEvaluationOperand(plan, use.operand);
        const auto* value = std::get_if<ValueId>(&operand); if (!value) continue;
        const auto* origin = std::get_if<OpResult>(&graph.values[value->value].origin);
        const auto id = UseId{static_cast<std::uint32_t>(i)};
        if (origin && owned_base(id, origin->op)) continue;
        if (sole[value->value]) multiple[value->value] = 1; else sole[value->value] = id;
        if (const auto* phi = std::get_if<ValueId>(&use.owner)) {
          if (keep[value->value] && keep[value->value] != *phi) multiple_keeps[value->value] = 1;
          else keep[value->value] = *phi;
        }
      }
      const auto use_parent = [&](std::size_t at, ValueId value) {
        if (sole[value.value] && !multiple[value.value]) parents[at] = graph.uses[sole[value.value]->value].owner;
        else if (keep[value.value] && !multiple_keeps[value.value]) parents[at] = *keep[value.value];
      };
      const auto member_owners = EvaluationMemberOwners(plan);
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        budget.Step(); if (roles[i] == Role::kIgnored || roles[i] == Role::kModuleGuard || fields[i]) continue;
        const auto& placement = plan.operations[i]; const auto& op = graph.ops[i];
        const OpId id{static_cast<std::uint32_t>(i)};
        if (placement.kind == EvaluationKind::kMemberProjection) {
          const auto allocation = ObjectInstallationOwner(graph, member_owners, i);
          // The checked member installation and its operands execute in this
          // construction. Keep every original event in the arm census.
          if (allocation && roles[allocation->value] == Role::kAllocation) {
            parents[i] = *allocation;
            roles[i] = Role::kOwnedEffect;
            continue;
          }
        }
        if (plan.argument_prefixes.Owns(id)) {
          parents[i] = graph.uses[plan.argument_prefixes.owners[i]->value].owner;
          roles[i] = Role::kOwnedEffect;
          continue;
        }
        // A staged allocation may be placed at its first field's base before
        // fusion. That field already belongs to the allocation. Use the external
        // occurrence census for ancestry and let Native check the final placement.
        if (placement.consumer && placement.kind != EvaluationKind::kRoot &&
            placement.kind != EvaluationKind::kLogicalValue &&
            !owned_base(*placement.consumer, id))
          parents[i] = graph.uses[placement.consumer->value].owner;
        else if (op.result) use_parent(i, ResolveEvaluationValue(plan, *op.result));
      }
      for (std::size_t i = 0; i < graph.values.size(); ++i) {
        budget.Step(); if (graph.values[i].life != ValueLife::kLive || !std::holds_alternative<PhiDefinition>(graph.values[i].origin)) continue;
        const auto at = graph.ops.size() + i; roles[at] = Role::kPhi; use_parent(at, ValueId{static_cast<std::uint32_t>(i)});
      }
      // A saved joint phi is evaluated at its first proved predicate and read
      // from storage by the remaining guarded uses. Keep the original phi node.
      for (const auto& joint : joints) {
        budget.Step(); if (joint.snapshot) parents[graph.ops.size() + joint.value.value] = graph.uses[joint.keep.value].owner;
      }
      const auto bind_effect = [&](OpId effect, Node owner) {
        budget.Step();
        if (parents[effect.value]) return;
        parents[effect.value] = owner;
        roles[effect.value] = Role::kOwnedEffect;
      };
      for (const auto& region : regions) {
        budget.Step(); parents[region.branch.value] = region.merged;
        for (const auto& condition : region.conditions) { budget.Step(); parents[condition.branch.value] = region.merged; }
        if (region.logical) for (const auto branch : region.logical->shared_branches) { budget.Step(); parents[branch.value] = region.merged; }
        for (const auto effect : region.arm_effects) bind_effect(effect, region.merged);
        for (const auto& prefix : region.original_condition_prefixes) {
          budget.Step();
          const auto at = prefix.operation.value;
          if (roles[at] != Role::kOperation) continue;
          // A scalar test can explicitly save a root before a later effect.
          // The value-use parent reads that save; the test prefix evaluates it.
          parents[at] = prefix.branch;
          roles[at] = Role::kOwnedEffect;
        }
      }
      std::size_t ordered = 0;
      for (std::size_t i = 0; i < count; ++i) {
        budget.Step(); if (state[i] != Visit::kUnseen) continue;
        auto at = i; std::size_t depth = 0;
        while (state[at] == Visit::kUnseen) {
          budget.Step(); state[at] = Visit::kActive; path[depth++] = at;
          if (!parents[at]) break;
          at = Slot(*parents[at]); RequireTree(at < count, TreeStructureError::kOwnership);
        }
        const bool cycle = parents[at] && state[at] == Visit::kActive;
        while (depth) {
          budget.Step(); at = path[--depth];
          if (cycle) { parents[at].reset(); invalid[at] = 1; }
          state[at] = Visit::kDone; order[ordered++] = at;
        }
      }
      // Retained values outside the conditional execution scope are leaves,
      // not proposed replays. Dominance and the existing storage proof define
      // this cut; allocation order, PC distance and register identity do not.
      for (std::size_t n = 0; n < ordered; ++n) {
        budget.Step(); const auto at = order[n];
        if (!scopes[at] && parents[at]) scopes[at] = scopes[Slot(*parents[at])];
        if (!scopes[at] || !parents[at]) continue;
        std::optional<ValueId> value; WorkBlockId block{};
        if (at < graph.ops.size()) {
          if (plan.operations[at].kind != EvaluationKind::kRoot) continue;
          value = graph.ops[at].result; block = graph.ops[at].block;
        } else {
          const auto v = at - graph.ops.size();
          if (roles[at] != Role::kPhi || (!plan.logical_values.empty() && plan.logical_values[v])) continue;
          value = ValueId{static_cast<std::uint32_t>(v)}; block = std::get<PhiDefinition>(graph.values[v].origin).block;
        }
        if (value && !dominators.Dominates({scopes[at]->value}, {block.value}) && HasRetainedEvaluationValue(graph, plan, *value)) parents[at].reset();
      }
      for (std::size_t i = 0; i < count; ++i) { budget.Step(); if (parents[i]) ++starts[Slot(*parents[i]) + 1]; }
      for (std::size_t i = 1; i < starts.size(); ++i) { budget.Step(); starts[i] += starts[i - 1]; }
      budget.Step(count); std::copy_n(starts.begin(), count, cursor.begin());
      for (std::size_t i = 0; i < count; ++i) { budget.Step(); if (parents[i]) children[cursor[Slot(*parents[i])]++] = i; }
      std::size_t point = 0;
      for (std::size_t root = 0; root < count; ++root) {
        budget.Step(); if (parents[root]) continue;
        std::size_t depth = 1; path[0] = root; begin[root] = point++; cursor[root] = starts[root];
        while (depth) {
          budget.Step(); const auto at = path[depth - 1];
          if (cursor[at] == starts[at + 1]) { end[at] = point; --depth; continue; }
          const auto child = children[cursor[at]++]; begin[child] = point++; cursor[child] = starts[child]; path[depth++] = child;
        }
      }
      RequireTree(point == count, TreeStructureError::kOwnership);
      for (auto n = ordered; n; --n) {
        budget.Step(); const auto at = order[n - 1]; if (!parents[at]) continue;
        auto& parent = events[Slot(*parents[at])]; const auto& child = events[at]; parent.count += child.count;
        if (child.first) parent.first = parent.first ? std::min(*parent.first, *child.first) : child.first;
        if (child.last) parent.last = parent.last ? std::max(*parent.last, *child.last) : child.last;
      }
      for (std::size_t i = 0; i < count; ++i) { budget.Step(); bad[i] = !Native(i); fenwick[begin[i] + 1] = bad[i]; }
      for (std::size_t p = 1; p < fenwick.size(); ++p) {
        budget.Step(); const auto parent = p + (p & (~p + 1)); if (parent < fenwick.size()) fenwick[parent] += fenwick[p];
      }
    }
    budget.Release(budget.ActiveBytes() - retained);
    for (std::size_t i = 1; i < prefix.size(); ++i) { budget.Step(); prefix[i] += prefix[i - 1]; }
    for (const auto& edge : graph.edges) { budget.Step(); if (edge.kind != FlowEdgeKind::kException) ++incoming[edge.target.value]; }
    IndexConstructionGroups(regions);
  }
  bool CoversArm(const SelectionRegion& region, const SelectionConstructionArm& arm) const {
    budget.Step();
    if (arm.entry.value >= graph.edges.size() || arm.producer.value >= graph.ops.size()) return false;
    const auto start = graph.edges[arm.entry.value].target;
    const auto range = dominators.nodes[start.value]; const auto& owned = events[arm.producer.value];
    return OwnsSelectionArmEntries(graph, arm.entry, incoming[start.value], region.conditions, budget) &&
        range.begin && owned.first && owned.last &&
        *owned.first >= range.begin && *owned.last < range.end &&
        owned.count == prefix[range.end] - prefix[range.begin];
  }
  bool Covers(const ConstructionDependencies::Arm& arm,
              std::span<const DiscardedSelection* const> effects) const {
    if (effects.empty()) return CoversArm(*arm.selection, *arm.construction);
    const auto entry = arm.construction->entry;
    const auto start = graph.edges[entry.value].target;
    const auto scope = dominators.nodes[start.value];
    if (!scope.begin || !OwnsSelectionArmEntries(graph, entry, incoming[start.value], arm.selection->conditions, budget))
      return false;
    std::size_t count = 1 + effects.size();
    for (const auto* effect : effects) for (const auto& path : effect->arms) {
      budget.Step(); count += path.roots.size();
    }
    const auto before = budget.ActiveBytes();
    bool covered = false;
    {
      std::vector<OpId> roots;
      budget.Array(roots, count);
      std::size_t at = 0;
      roots[at++] = arm.construction->producer;
      for (const auto* effect : effects) {
        budget.Step(); roots[at++] = effect->branch;
        for (const auto& path : effect->arms) for (const auto root : path.roots) {
          budget.Step(); roots[at++] = root;
        }
      }
      std::sort(roots.begin(), roots.end(), [&](OpId first, OpId second) {
        budget.Step(); return begin[first.value] < begin[second.value];
      });
      auto remaining = prefix[scope.end] - prefix[scope.begin];
      std::size_t previous = 0;
      covered = std::ranges::all_of(roots, [&](OpId root) {
        budget.Step(); const auto& owned = events[root.value];
        if (begin[root.value] < previous || owned.count > remaining ||
            (owned.count && (!owned.first || !owned.last || *owned.first < scope.begin || *owned.last >= scope.end)))
          return false;
        previous = end[root.value];
        remaining -= owned.count;
        return true;
      }) && remaining == 0;
    }
    budget.Release(budget.ActiveBytes() - before);
    return covered;
  }
  void IndexConstructionGroups(std::span<const SelectionRegion> regions) {
    budget.Array(groups, regions.size());
    budget.Array(group_for_branch, graph.ops.size());
    const auto retained = budget.ActiveBytes();
    std::size_t scratch;
    {
      std::vector<std::optional<ValueId>> visited;
      budget.Array(visited, graph.ops.size());
      scratch = budget.ActiveBytes() - retained;
      // Discovery lists children before their owners. A contained decision
      // with the same phi is emitted by the parent, so its construction arms
      // must pass the same admission check before the parent can publish.
      for (auto i = regions.size(); i-- > 0;) {
        budget.Step(); const auto& region = regions[i];
        auto index = i;
        if (region.parent) {
          const auto parent = *region.parent;
          RequireTree(visited[parent.value].has_value(), TreeStructureError::kOwnership);
          if (visited[parent.value] == region.merged) index = group_for_branch[parent.value];
        }
        visited[region.branch.value] = region.merged;
        group_for_branch[region.branch.value] = index;
        auto& group = groups[index];
        group.count += region.constructions.size();
        for (const auto& arm : region.constructions) group.covered &= CoversArm(region, arm);
      }
      std::size_t total = 0;
      for (auto& group : groups) {
        budget.Step(); group.first = total; total += group.count; group.count = 0;
      }
      budget.Array(required_arms, total);
      for (const auto& region : regions) {
        budget.Step(); auto& group = groups[group_for_branch[region.branch.value]];
        for (const auto& arm : region.constructions) {
          budget.Step(); required_arms[group.first + group.count++] = {&region, &arm};
        }
      }
    }
    budget.Release(scratch);
  }
  bool Ready(const SelectionRegion& region) const {
    budget.Step();
    const auto& group = groups[group_for_branch[region.branch.value]];
    if (!group.covered) return false;
    // Topology and arm coverage stay fixed. Recheck native dependencies
    // against the placements changed since this group was indexed.
    for (const auto& arm : std::span(required_arms).subspan(group.first, group.count))
      if (!Ready(arm)) return false;
    return true;
  }
  bool Ready(const ConstructionDependencies::Arm& arm) const {
    budget.Step(); const auto root = arm.construction->producer;
    return Sum(end[root.value]) == Sum(begin[root.value]);
  }
  bool CoverArmDependencies(const ConstructionDependencies::Arm& arm,
      std::span<const SelectionRegion* const> selections, std::span<const PendingPrefix> pending_prefixes) {
    budget.Step(); const auto root = arm.construction->producer.value;
    const auto pending = Sum(end[root]) - Sum(begin[root]);
    if (!pending || !plan.phis) return pending == 0;
    // The ordinary readiness index classifies individual operands. An
    // already-checked selection can also own executable copy RHSs and
    // produce retained sibling bindings without inlining their reads.
    // Credit only events within this construction's own dependency range.
    const auto retained = budget.ActiveBytes();
    const auto previous_capacity = arm_credits.capacity();
    bool covered = false;
    {
      std::vector<std::size_t> members;
      const auto credit = [&](std::size_t slot) {
        budget.Step();
        if (!bad[slot] || !Inside(root, slot)) return;
        if (members.size() == members.capacity()) {
          const auto old = members.capacity();
          const auto next = old + old / 2 + 1;
          budget.Admit(next, sizeof(std::size_t)); members.reserve(next);
          budget.Admit(members.capacity() - next, sizeof(std::size_t));
          budget.Release(old * sizeof(std::size_t));
        }
        members.push_back(slot);
      };
      for (const auto& prefix : pending_prefixes) {
        budget.Step();
        const auto& keep = graph.uses[prefix.keep.value];
        const auto* phi = std::get_if<ValueId>(&keep.owner);
        const auto* edge = keep.incoming ? std::get_if<EdgeId>(&*keep.incoming) : nullptr;
        // The original keep may feed a forwarded child of the enclosing
        // selection. Its SSA dependency must stay inside that selection.
        if (keep.role == OperandRole::kPhiInput && phi && edge &&
            graph.edges[edge->value].kind != FlowEdgeKind::kException &&
            Inside(Slot(prefix.enclosing), Slot(*phi)) && Inside(Slot(*phi), Slot(prefix.value)))
          credit(Slot(prefix.value));
      }
      const auto bundle_for = [&](EdgeId edge) -> const PhiBundle* {
        const auto& bundles = plan.phis->bundles;
        const IncomingKey incoming{edge};
        const auto at = std::lower_bound(bundles.begin(), bundles.end(), incoming,
            [&](const PhiBundle& bundle, const IncomingKey& key) {
              budget.Step(); return IncomingLess(bundle.incoming, key);
            });
        return at != bundles.end() && SameIncoming(at->incoming, incoming) ? &*at : nullptr;
      };
      for (const auto* selection : selections) {
        budget.Step();
        if (!selection->copy_arms || !selection->complete_phi || selection->logical ||
            !selection->keep_input || !selection->evaluate_input || selection->HasSharedInputs() ||
            plan.logical_values[selection->merged.value] != selection->branch ||
            !SelectionCopyBinding(plan, selection->merged)) continue;
        const auto* keep = bundle_for(*selection->keep_input);
        const auto* evaluate = bundle_for(*selection->evaluate_input);
        if (!keep || !evaluate || keep == evaluate) continue;
        for (const auto effect : selection->arm_effects) {
          budget.Step(); const auto& placement = plan.operations[effect.value];
          if (placement.kind == EvaluationKind::kRoot && placement.temporary) credit(effect.value);
        }
        // Both original exits must write this sibling. Scratch destinations,
        // aliases and bindings supplied by another exit confer no credit.
        std::size_t destinations_bytes;
        {
          std::vector<ValueId> destinations;
          budget.Array(destinations, keep->schedule.steps.size());
          destinations_bytes = destinations.capacity() * sizeof(ValueId);
          std::size_t count = 0;
          for (const auto& copy : keep->schedule.steps) {
            budget.Step();
            if (const auto* value = std::get_if<ValueId>(&copy.destination)) destinations[count++] = *value;
          }
          const auto less = [&](ValueId first, ValueId second) { budget.Step(); return first < second; };
          const auto writes = std::span(destinations).first(count);
          std::sort(writes.begin(), writes.end(), less);
          for (const auto& copy : evaluate->schedule.steps) {
            budget.Step(); const auto* value = std::get_if<ValueId>(&copy.destination);
            if (!value || !std::binary_search(writes.begin(), writes.end(), *value, less)) continue;
            const auto* phi = std::get_if<PhiDefinition>(&graph.values[value->value].origin);
            if (phi && phi->block == selection->join) credit(Slot(*value));
          }
        }
        budget.Release(destinations_bytes);
      }
      const auto less = [&](std::size_t first, std::size_t second) { budget.Step(); return first < second; };
      std::sort(members.begin(), members.end(), less);
      budget.Step(members.size());
      members.erase(std::unique(members.begin(), members.end()), members.end());
      covered = members.size() == pending;
      if (covered) {
        const auto size = arm_credits.size() + members.size();
        if (size > arm_credits.capacity()) {
          const auto old = arm_credits.capacity();
          const auto capacity = std::max(size, old + old / 2 + 1);
          budget.Admit(capacity, sizeof(std::size_t));
          arm_credits.reserve(capacity);
          budget.Admit(arm_credits.capacity() - capacity, sizeof(std::size_t));
          budget.Release(old * sizeof(std::size_t));
        }
        for (const auto slot : members) {
          SetPending(slot, false);
          arm_credits.push_back(slot);
        }
      }
    }
    budget.Release(budget.ActiveBytes() - retained -
        (arm_credits.capacity() - previous_capacity) * sizeof(std::size_t));
    return covered;
  }
  void ClearArmCredits() {
    for (const auto slot : arm_credits) Refresh(slot);
    const auto bytes = arm_credits.capacity() * sizeof(std::size_t);
    std::vector<std::size_t>{}.swap(arm_credits);
    budget.Release(bytes);
  }
  std::span<const ConstructionDependencies::Arm> CoveredArms(const SelectionRegion& region) const {
    budget.Step(); const auto& group = groups[group_for_branch[region.branch.value]];
    if (!group.covered) return {};
    return std::span(required_arms).subspan(group.first, group.count);
  }
  std::span<const ConstructionDependencies::Arm> CandidateArms(const SelectionRegion& region) const {
    budget.Step();
    const auto& group = groups[group_for_branch[region.branch.value]];
    return std::span(required_arms).subspan(group.first, group.count);
  }
};
ConstructionDependencies::ConstructionDependencies(const ValueProgram& graph, const EvaluationPlan& plan,
    std::span<const SelectionRegion> regions, const ClosedPureOperands& closed, TreeCheckBudget& budget,
    std::span<const JointSelectionUse> joints,
    std::span<const std::optional<OpId>> module_peers) : budget_(budget) {
  const auto retained = budget.ActiveBytes(); budget.Admit(1, sizeof(Impl));
  impl_ = std::make_unique<Impl>(graph, plan, regions, closed, budget, joints, module_peers);
  bytes_ = budget.ActiveBytes() - retained;
}
ConstructionDependencies::~ConstructionDependencies() {
  const auto retained = bytes_ + impl_->arm_credits.capacity() * sizeof(std::size_t);
  impl_.reset();
  budget_.Release(retained);
}
bool ConstructionDependencies::Ready(const SelectionRegion& region) const { return impl_->Ready(region); }
bool ConstructionDependencies::Ready(const Arm& arm) const { return impl_->Ready(arm); }
bool ConstructionDependencies::CoverArmDependencies(const Arm& arm,
    std::span<const SelectionRegion* const> selections, std::span<const PendingPrefix> pending_prefixes) {
  return impl_->CoverArmDependencies(arm, selections, pending_prefixes);
}
void ConstructionDependencies::ClearArmCredits() { impl_->ClearArmCredits(); }
std::span<const ConstructionDependencies::Arm> ConstructionDependencies::CoveredArms(const SelectionRegion& region) const {
  return impl_->CoveredArms(region);
}
std::span<const ConstructionDependencies::Arm> ConstructionDependencies::CandidateArms(const SelectionRegion& region) const {
  return impl_->CandidateArms(region);
}
bool ConstructionDependencies::Covers(const Arm& arm, std::span<const DiscardedSelection* const> effects) const {
  return impl_->Covers(arm, effects);
}
void ConstructionDependencies::Refresh(OpId op) { impl_->Refresh(op.value); }
void ConstructionDependencies::Refresh(ValueId value) { impl_->Refresh(impl_->graph.ops.size() + value.value); }
}
