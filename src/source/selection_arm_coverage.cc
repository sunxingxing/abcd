// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "selection_arm_coverage.h"
#include "assignment_values.h"
#include "evaluation_aliases.h"
#include "cell_evaluation.h"
#include "module_evaluation.h"
#include "tree_checks.h"
#include <iterator>
namespace abcd::source {
namespace {
using namespace analysis;
bool ControlOnly(const ValueOp& op) {
  return op.normal == LanguageEffect::kNone && op.before_throw == LanguageEffect::kNone &&
      op.exceptional == ExceptionalCompletion::kImpossible &&
      (std::holds_alternative<ValueNop>(op.operation) ||
       std::holds_alternative<ValueJump>(op.operation) ||
       std::holds_alternative<ValueBranch>(op.operation));
}
}
SelectionArmCoverage::SelectionArmCoverage(const ValueProgram& graph, const EvaluationPlan& plan,
    std::span<const SelectionRegion> selections, TreeCheckBudget& budget)
    : graph_(graph), budget_(budget) {
  CheckAvailability(owned_availability_);
  Build(plan, selections, nullptr);
}
SelectionArmCoverage::SelectionArmCoverage(const ValueProgram& graph, const EvaluationPlan& plan,
    std::span<const SelectionRegion> selections, TreeCheckBudget& budget,
    const ModuleEvaluationIndex& modules, std::optional<ValueFlowProof>& availability)
    : graph_(graph), budget_(budget) {
  CheckAvailability(availability);
  Build(plan, selections, &modules);
}
void SelectionArmCoverage::CheckAvailability(std::optional<ValueFlowProof>& availability) {
  dominators_ = &NormalSelectionDominators(graph_, budget_, availability);
}
const DominatorTree& NormalSelectionDominators(const ValueProgram& graph, TreeCheckBudget& budget,
    std::optional<ValueFlowProof>& availability) {
  RequireTree(graph.phases.empty(), TreeStructureError::kOwnership);
  if (!availability) {
    auto checked = VerifyValueFlow(graph, budget.Remaining());
    if (const auto* error = std::get_if<ValueAvailabilityError>(&checked)) {
      if (*error == ValueAvailabilityError::kWorkLimit) throw TreeStructureError::kWorkLimit;
      if (*error == ValueAvailabilityError::kResourceLimit) throw TreeStructureError::kResourceLimit;
      throw TreeStructureError::kOwnership;
    }
    availability.emplace(std::get<ValueFlowProof>(std::move(checked)));
    budget.Admit(availability->allocated_bytes, 1);
    budget.Step(availability->work);
    // Availability returns only the dominator tree. Its predecessor and Phi
    // validation storage has already been destroyed before the arm census.
    budget.Release(availability->allocated_bytes - availability->RetainedBytes());
  }
  RequireTree(availability->revision == graph.revision && availability->cfg_revision == graph.cfg_revision &&
      availability->dominators.nodes.size() == graph.blocks.size(), TreeStructureError::kOwnership);
  return availability->dominators;
}
void SelectionArmCoverage::Build(const EvaluationPlan& plan,
    std::span<const SelectionRegion> selections, const ModuleEvaluationIndex* modules) {
  const auto& graph = graph_;
  auto& budget = budget_;
  budget.Array(events_, graph.ops.size());
  budget.Array(prefix_, graph.blocks.size() + 2);
  budget.Array(incoming_, graph.blocks.size());
  const auto retained = budget.ActiveBytes();
  {
    std::optional<ModuleEvaluationIndex> local_modules;
    if (!modules) {
      auto indexed = IndexModuleEvaluations(graph, plan.modules, budget.Remaining());
      if (const auto* error = std::get_if<EvaluationFailure>(&indexed)) {
        if (*error == EvaluationError::kWorkLimit) throw TreeStructureError::kWorkLimit;
        if (*error == EvaluationError::kResourceLimit) throw TreeStructureError::kResourceLimit;
        throw TreeStructureError::kOwnership;
      }
      local_modules.emplace(std::get<ModuleEvaluationIndex>(std::move(indexed)));
      modules = &*local_modules;
      budget.Admit(modules->allocated_bytes, 1);
      budget.Step(modules->work);
    }
    // Operation and Phi owners occupy disjoint index ranges. Keep the
    // operation aggregates in their final storage and stage only Phi rows.
    using Node = std::variant<OpId, ValueId>;
    constexpr auto max_nodes = std::numeric_limits<std::uint32_t>::max();
    RequireTree(graph.ops.size() <= max_nodes && graph.values.size() <= max_nodes - graph.ops.size(),
        TreeStructureError::kResourceLimit);
    const auto op_count = static_cast<std::uint32_t>(graph.ops.size());
    const auto count = op_count + static_cast<std::uint32_t>(graph.values.size());
    std::vector<std::optional<std::uint32_t>> parents;
    std::vector<Events> phi_events;
    budget.Array(parents, count);
    budget.Array(phi_events, graph.values.size());
    const auto slot = [&](const Node& node) -> std::uint32_t {
      if (const auto* op = std::get_if<OpId>(&node)) {
        RequireTree(op->value < op_count, TreeStructureError::kOwnership);
        return op->value;
      }
      const auto value = std::get<ValueId>(node).value;
      RequireTree(value < graph.values.size(), TreeStructureError::kOwnership);
      return op_count + value;
    };
    const auto event = [&](std::uint32_t node) -> Events& {
      return node < op_count ? events_[node] : phi_events[node - op_count];
    };
    const auto attach = [&](Node node, UseId use) {
      RequireTree(use.value < graph.uses.size(), TreeStructureError::kOwnership);
      parents[slot(node)] = slot(graph.uses[use.value].owner);
    };
    const auto member_owners = EvaluationMemberOwners(plan);
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      budget.Step(); const auto& op = graph.ops[i]; const auto& placement = plan.operations[i];
      if (op.life != ValueLife::kLive || placement.kind == EvaluationKind::kAlias ||
          placement.kind == EvaluationKind::kElidedPure) continue;
      // Initialization discharges this guard, not its ordered lexical read.
      // The caller still owes the enclosing capture/activation proof.
      if (plan.cells && IsInitializedCellGuard(graph, *plan.cells, OpId{static_cast<std::uint32_t>(i)})) continue;
      if (!ControlOnly(op)) {
        const auto point = dominators_->nodes[op.block.value].begin;
        events_[i] = {.count = 1, .first = point, .last = point, .original_event = true};
        ++prefix_[point + 1];
      }
      // A module guard remains an event owned by its verified read. Counting
      // it as an unrelated root loses an otherwise closed operand forest;
      // dropping it would lose the guard's exceptional obligation. The common
      // module index validates the original pair before this ownership edge.
      if (placement.kind == EvaluationKind::kModuleGuard && !modules->peers.empty() && modules->peers[i])
        parents[i] = modules->peers[i]->value;
      // Replay the checked installation at its original allocation, keeping
      // its original events in the total for this arm.
      if (placement.kind == EvaluationKind::kMemberProjection)
        if (const auto allocation = ObjectInstallationOwner(graph, member_owners, i))
          parents[i] = allocation->value;
      // Any verified expression yielding this phi input can own an arm.
      // Coverage counts its full native operand forest against the dominated
      // region; the producer's operation kind is not a syntax admission list.
      const bool assignment = placement.consumer && AssignmentProducer(plan, *placement.consumer) == OpId{static_cast<std::uint32_t>(i)};
      events_[i].native = placement.kind == EvaluationKind::kPhiInput &&
          ((op.result && graph.values[op.result->value].domain.IsLanguage()) || assignment);
      switch (placement.kind) {
        case EvaluationKind::kInline: case EvaluationKind::kPhiInput:
        case EvaluationKind::kPredicateSnapshot: case EvaluationKind::kLogicalLeft:
        case EvaluationKind::kNestedLiteral:
          if (placement.consumer) attach(OpId{static_cast<std::uint32_t>(i)}, *placement.consumer);
          break;
        default: break;
      }
      const OpId id{static_cast<std::uint32_t>(i)};
      if (plan.argument_prefixes.Owns(id)) attach(id, *plan.argument_prefixes.owners[i]);
      if (placement.kind == EvaluationKind::kInline && placement.consumer) {
        const auto* conversion = std::get_if<ValueUnary>(&op.operation);
        if (!conversion || conversion->op != UnaryOperator::kToNumeric) continue;
        // The old value is produced by the native postfix expression. Its
        // original load, arithmetic and write remain events in this arm;
        // the already paired update places them in the conversion's forest.
        const auto load = EvaluationProducer(graph, plan, op.first_use);
        if (load && plan.operations[load->value].kind == EvaluationKind::kCellUpdate) {
          const auto cell = AbsorbedCellPostfix(graph, plan, id);
          RequireTree(cell && cell->load == *load &&
              plan.operations[cell->store.value].kind == EvaluationKind::kCellUpdate,
              TreeStructureError::kOwnership);
          for (const auto part : {cell->load, cell->update, cell->store}) {
            budget.Step();
            RequireTree(!parents[part.value], TreeStructureError::kOwnership);
            parents[part.value] = id.value;
          }
        } else if (const auto update = PostfixUpdateOf(graph, plan, id)) {
          RequireTree(!parents[update->value], TreeStructureError::kOwnership);
          parents[update->value] = id.value;
        }
      }
    }
    if (plan.literals) for (const auto& object : plan.literals->objects) {
      budget.Step(); const auto allocation = object.allocation;
      const bool projected = !plan.logical_objects.empty() && plan.logical_objects[allocation.value];
      const auto kind = plan.operations[allocation.value].kind;
      events_[allocation.value].native = (object.form == LiteralForm::kExpression || projected) &&
          (kind == EvaluationKind::kInline || kind == EvaluationKind::kPhiInput || kind == EvaluationKind::kNestedLiteral);
      for (std::size_t d = 0; d < object.count; ++d) {
        budget.Step(); const auto field = plan.literals->definitions[object.first + d];
        if (plan.operations[field.value].kind == EvaluationKind::kInitializer)
          parents[field.value] = allocation.value;
      }
    }
    // A sealed field owns its test and both discarded arms. The leaves keep
    // their own operand subtrees, so replay can still check each original
    // path independently of the enclosing literal's event census.
    for (const auto& field : plan.literal_fields.selections) {
      budget.Step();
      RequireTree(field.field.value < graph.ops.size() &&
          plan.operations[field.field.value].kind == EvaluationKind::kInitializer, TreeStructureError::kOwnership);
      const auto attach_effect = [&](OpId root) {
        budget.Step();
        RequireTree(root.value < graph.ops.size() && !parents[root.value], TreeStructureError::kOwnership);
        parents[root.value] = field.field.value;
      };
      attach_effect(field.selection.branch);
      for (const auto& arm : field.selection.arms) for (const auto root : arm.roots) attach_effect(root);
    }
    // The array proof owns the original spread, writes and private cursor
    // steps. Their operand placements above already lead to those steps.
    if (const auto* arrays = ArrayInitializations(plan)) for (const auto& array : arrays->arrays) {
      budget.Step();
      for (std::size_t i = 0; i < array.count; ++i) {
        budget.Step(); parents[arrays->steps[array.first + i].operation.value] = array.allocation.value;
      }
    }
    // A published selection owns its structured child selections as well as
    // flat decision predicates. A same-phi child needs no separate native phi
    // marker; prefix_parent only orders proofs and grants no such ownership.
    if (!selections.empty()) {
      const auto before_selection = budget.ActiveBytes();
      {
        enum class Visit : std::uint8_t { kUnseen, kActive, kDone };
        std::vector<std::optional<std::size_t>> selected;
        std::vector<Visit> selection_state;
        std::vector<std::uint8_t> native;
        std::vector<std::size_t> selection_path;
        budget.Array(selected, graph.ops.size()); budget.Array(selection_state, selections.size());
        budget.Array(native, selections.size()); budget.Array(selection_path, selections.size());
        for (std::size_t i = 0; i < selections.size(); ++i) {
          budget.Step(); selected[selections[i].branch.value] = i;
          const auto& region = selections[i]; const auto& placement = plan.operations[region.branch.value];
          if (plan.logical_values.empty() || plan.logical_values[region.merged.value] != region.branch ||
              placement.kind != EvaluationKind::kLogicalValue || !placement.consumer) continue;
          native[i] = 1; attach(region.merged, *placement.consumer);
        }
        for (std::size_t i = 0; i < selections.size(); ++i) {
          budget.Step(); if (selection_state[i] == Visit::kDone) continue;
          auto at = i; std::size_t depth = 0;
          while (selection_state[at] == Visit::kUnseen) {
            budget.Step(); selection_state[at] = Visit::kActive; selection_path[depth++] = at;
            const auto parent = selections[at].parent;
            if (native[at] || !parent) break;
            RequireTree(parent->value < selected.size() && selected[parent->value].has_value(), TreeStructureError::kOwnership);
            at = *selected[parent->value];
          }
          RequireTree(native[at] || !selections[at].parent || selection_state[at] == Visit::kDone, TreeStructureError::kOwnership);
          while (depth) {
            budget.Step(); const auto child = selection_path[--depth]; const auto parent = selections[child].parent;
            if (!native[child] && parent) {
              const auto p = *selected[parent->value];
              native[child] = native[p] && selections[child].merged == selections[p].merged;
            }
            selection_state[child] = Visit::kDone;
          }
        }
        for (std::size_t i = 0; i < selections.size(); ++i) {
          budget.Step(); if (!native[i]) continue; const auto& region = selections[i];
          parents[region.branch.value] = slot(region.merged);
          for (const auto effect : region.arm_effects) {
            budget.Step(); RequireTree(!parents[effect.value], TreeStructureError::kOwnership);
            parents[effect.value] = slot(region.merged);
          }
          for (const auto& condition : region.conditions) {
            budget.Step(); parents[condition.branch.value] = slot(region.merged);
          }
          if (region.original_prefix) for (const auto prefix : *region.original_prefix) {
            budget.Step(); RequireTree(!parents[prefix.value], TreeStructureError::kOwnership);
            parents[prefix.value] = slot(region.branch);
          }
          for (const auto& prefix : region.original_condition_prefixes) {
            budget.Step(); RequireTree(!parents[prefix.operation.value], TreeStructureError::kOwnership);
            parents[prefix.operation.value] = slot(prefix.branch);
          }
          if (region.logical) for (const auto branch : region.logical->shared_branches) {
            budget.Step(); parents[branch.value] = slot(region.merged);
          }
        }
      }
      budget.Release(budget.ActiveBytes() - before_selection);
    }
    // This is the expression ownership forest, not CFG adjacency. Visit
    // each root once to assign subtree intervals and merge event bounds on
    // exit. A component without a root violates the single-parent proof.
    std::vector<std::optional<std::uint32_t>> heads, next;
    std::vector<std::uint32_t> path;
    budget.Array(heads, count);
    budget.Array(next, count);
    budget.Array(path, count);
    for (std::uint32_t i = 0; i < count; ++i) {
      budget.Step();
      if (!parents[i]) continue;
      const auto parent = *parents[i];
      next[i] = heads[parent];
      heads[parent] = i;
    }
    std::uint32_t point = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
      budget.Step();
      if (parents[i]) continue;
      std::size_t depth = 1;
      path[0] = i;
      event(i).ownership_begin = point++;
      while (depth) {
        budget.Step();
        const auto at = path[depth - 1];
        if (const auto child = heads[at]) {
          heads[at] = next[*child];
          path[depth++] = *child;
          event(*child).ownership_begin = point++;
          continue;
        }
        auto& child = event(at);
        child.ownership_end = point;
        --depth;
        if (!depth || !child.count) continue;
        auto& parent = event(path[depth - 1]);
        parent.first = parent.count ? std::min(parent.first, child.first) : child.first;
        parent.last = parent.count ? std::max(parent.last, child.last) : child.last;
        parent.count += child.count;
      }
    }
    RequireTree(point == count, TreeStructureError::kOwnership);
  }
  budget.Release(budget.ActiveBytes() - retained);
  for (std::size_t i = 1; i < prefix_.size(); ++i) { budget.Step(); prefix_[i] += prefix_[i - 1]; }
  for (const auto& edge : graph.edges) {
    budget.Step(); if (edge.kind != FlowEdgeKind::kException) ++incoming_[edge.target.value];
  }
}
bool OwnsSelectionArmEntries(const ValueProgram& graph, EdgeId entry, std::uint32_t normal_incoming,
    std::span<const SelectionCondition> conditions, TreeCheckBudget& budget) {
  const auto& original = graph.edges[entry.value];
  if (original.kind == FlowEdgeKind::kException) return false;
  if (normal_incoming == 1) return true;
  if (conditions.empty() || conditions.size() != normal_incoming) return false;
  bool includes_entry = false;
  for (const auto& condition : conditions) {
    budget.Step();
    const auto& block = graph.blocks[graph.ops[condition.branch.value].block.value];
    const EdgeId edge{block.first_edge.value + (condition.shared_on_taken ? 0U : 1U)};
    const auto& port = graph.edges[edge.value];
    if (port.target != original.target || port.kind == FlowEdgeKind::kException) return false;
    includes_entry |= edge == entry;
  }
  return includes_entry;
}
bool SelectionArmCoverage::Covers(EdgeId entry, OpId root,
    std::span<const SelectionCondition> shared) const {
  budget_.Step();
  if (entry.value >= graph_.edges.size() || root.value >= events_.size() ||
      !events_[root.value].native ||
      !OwnsSelectionArmEntries(graph_, entry, incoming_[graph_.edges[entry.value].target.value], shared, budget_))
    return false;
  return CoversSequence(entry, std::span{&root, 1});
}
void SelectionArmCoverage::IndexDominatedOwners() {
  // The dominator and ownership forests already have subtree intervals.
  // Summarize the ownership ranks inside each dominated region once.
  std::vector<OwnershipRange> indexed;
  budget_.Array(indexed, graph_.blocks.size());
  for (std::size_t i = 0; i < events_.size(); ++i) {
    budget_.Step();
    if (!events_[i].original_event) continue;
    auto& range = indexed[graph_.ops[i].block.value];
    const std::size_t point = events_[i].ownership_begin;
    range.first = std::min(range.first, point);
    range.end = std::max(range.end, point + 1);
  }
  const auto retained = budget_.ActiveBytes();
  {
    std::vector<WorkBlockId> order;
    budget_.Array(order, dominators_->nodes.size());
    std::size_t reachable = 0;
    for (std::uint32_t i = 0; i < dominators_->nodes.size(); ++i) {
      budget_.Step();
      const auto point = dominators_->nodes[i].begin;
      if (!point) continue;
      order[point - 1] = WorkBlockId{i};
      ++reachable;
    }
    while (reachable) {
      budget_.Step();
      const auto id = order[--reachable];
      const auto parent = dominators_->nodes[id.value].parent;
      if (!parent) continue;
      auto& outer = indexed[parent->value];
      const auto& inner = indexed[id.value];
      outer.first = std::min(outer.first, inner.first);
      outer.end = std::max(outer.end, inner.end);
    }
  }
  budget_.Release(budget_.ActiveBytes() - retained);
  dominated_owners_ = std::move(indexed);
}
bool SelectionArmCoverage::CoversSuffix(EdgeId entry, WorkBlockId continuation, OpId root,
    std::span<const SelectionCondition> shared) {
  budget_.Step();
  if (root.value >= events_.size() || continuation.value >= dominators_->nodes.size() ||
      entry.value >= graph_.edges.size()) return false;
  const auto& event = events_[root.value];
  if (!event.native) return false;
  if (CoversRegion(continuation, std::span{&root, 1})) return true;
  const auto arm = graph_.edges[entry.value].target;
  const auto& scope = dominators_->nodes[arm.value];
  const auto& suffix = dominators_->nodes[continuation.value];
  if (!event.count || !scope.begin ||
      event.first < scope.begin || event.last >= scope.end ||
      suffix.begin < scope.begin || suffix.begin >= scope.end ||
      !OwnsSelectionArmEntries(graph_, entry, incoming_[arm.value], shared, budget_)) return false;
  if (dominated_owners_.empty()) IndexDominatedOwners();
  const auto& owned = dominated_owners_[continuation.value];
  return owned.first < owned.end && event.ownership_begin <= owned.first &&
      owned.end <= event.ownership_end;
}
bool SelectionArmCoverage::CoversSequence(EdgeId entry, std::span<const OpId> roots) const {
  budget_.Step();
  if (entry.value >= graph_.edges.size() || roots.empty() ||
      graph_.edges[entry.value].kind == FlowEdgeKind::kException) return false;
  return CoversRegion(graph_.edges[entry.value].target, roots);
}
bool SelectionArmCoverage::CoversLinearSequence(EdgeId entry, EdgeId exit,
    std::span<const std::optional<ValueId>> phis, std::span<const SelectionCondition> shared,
    std::span<const OpId> roots) const {
  budget_.Step();
  if (entry.value >= graph_.edges.size() || exit.value >= graph_.edges.size() ||
      graph_.edges[entry.value].kind == FlowEdgeKind::kException ||
      graph_.edges[exit.value].kind == FlowEdgeKind::kException || phis.size() != graph_.blocks.size()) return false;
  if (entry == exit) return roots.empty();
  const auto start = graph_.edges[entry.value].target;
  return OwnsSelectionArmEntries(graph_, entry, incoming_[start.value], shared, budget_) &&
      CoversLinearSequenceFrom(start, exit, phis, roots);
}
bool SelectionArmCoverage::CoversLinearSequenceFrom(WorkBlockId start, EdgeId exit,
    std::span<const std::optional<ValueId>> phis, std::span<const OpId> roots,
    std::optional<WorkBlockId> enclosing_arm) const {
  budget_.Step();
  if (start.value >= graph_.blocks.size() || exit.value >= graph_.edges.size() ||
      graph_.edges[exit.value].kind == FlowEdgeKind::kException || phis.size() != graph_.blocks.size()) return false;
  const auto end = graph_.edges[exit.value].source;
  const auto suffix = dominators_->nodes[start.value];
  const auto replay = [&](std::span<const OwnershipRange> owners) {
    std::size_t seen = 0, next = 0;
    // Replay the complete corridor in evaluation order. Operand forests may
    // start in the arm prefix, so in that case count only the events actually
    // visited here. Disjoint ownership ranges also check unordered events.
    auto block = start;
    for (std::size_t steps = 0; steps < graph_.blocks.size(); ++steps) {
      budget_.Step(); const auto& range = graph_.blocks[block.value];
      if (range.edge_count != 1 || graph_.edges[range.first_edge.value].kind == FlowEdgeKind::kException) return false;
      for (std::uint32_t i = 0; i < range.op_count; ++i) {
        budget_.Step(); const OpId id{range.first_op.value + i};
        const auto& event = events_[id.value];
        if (!event.original_event) continue;
        if (!owners.empty()) ++seen;
        if (OrderedEvaluation(graph_.ops[id.value])) {
          while (next < roots.size() && !Owns(roots[next], id)) ++next;
          if (next == roots.size()) return false;
        } else if (!owners.empty()) {
          const auto owner = std::upper_bound(owners.begin(), owners.end(), event.ownership_begin,
              [&](auto point, const auto& item) { budget_.Step(); return point < item.first; });
          if (owner == owners.begin() || event.ownership_begin >= std::prev(owner)->end) return false;
        }
      }
      if (block == end)
        return range.first_edge == exit && (owners.empty() || seen == prefix_[suffix.end] - prefix_[suffix.begin]);
      block = graph_.edges[range.first_edge.value].target;
      if (incoming_[block.value] != 1 || phis[block.value]) return false;
    }
    return false;
  };
  const bool needs_prefix = enclosing_arm && std::ranges::any_of(roots, [&](OpId id) {
    budget_.Step();
    if (id.value >= events_.size()) return false;
    const auto& event = events_[id.value];
    return event.count && (event.first < suffix.begin || event.last >= suffix.end);
  });
  if (!needs_prefix) return CoversRegion(start, roots) && replay({});
  if (enclosing_arm->value >= graph_.blocks.size()) return false;
  const auto arm = dominators_->nodes[enclosing_arm->value];
  if (!arm.begin || suffix.begin < arm.begin || suffix.begin >= arm.end) return false;
  const auto retained = budget_.ActiveBytes();
  const bool covered = [&] {
    std::vector<OwnershipRange> owners;
    budget_.Array(owners, roots.size());
    for (std::size_t i = 0; i < roots.size(); ++i) {
      budget_.Step();
      if (roots[i].value >= events_.size()) return false;
      const auto& event = events_[roots[i].value];
      const auto point = dominators_->nodes[graph_.ops[roots[i].value].block.value].begin;
      if (!event.count || event.first < arm.begin || event.last >= arm.end ||
          point < suffix.begin || point >= suffix.end) return false;
      owners[i] = {event.ownership_begin, event.ownership_end};
    }
    std::sort(owners.begin(), owners.end(), [&](const auto& a, const auto& b) {
      budget_.Step(); return a.first < b.first;
    });
    for (std::size_t i = 1; i < owners.size(); ++i) {
      budget_.Step();
      if (owners[i - 1].end > owners[i].first) return false;
    }
    return replay(owners);
  }();
  budget_.Release(budget_.ActiveBytes() - retained);
  return covered;
}
bool SelectionArmCoverage::Owns(OpId root, OpId operation) const {
  budget_.Step();
  const auto& owner = events_[root.value];
  const auto child = events_[operation.value].ownership_begin;
  return owner.ownership_begin <= child && child < owner.ownership_end;
}
bool SelectionArmCoverage::CoversRegion(WorkBlockId start, std::span<const OpId> roots) const {
  if (start.value >= graph_.blocks.size()) return false;
  const auto range = dominators_->nodes[start.value];
  if (!range.begin) return false;
  // The existing native-single-root path stays allocation-free.
  if (roots.size() == 1) {
    budget_.Step(); const auto root = roots.front();
    if (root.value >= events_.size()) return false;
    const auto& events = events_[root.value];
    return events.count && events.first >= range.begin && events.last < range.end &&
        events.count == prefix_[range.end] - prefix_[range.begin];
  }
  const auto retained = budget_.ActiveBytes();
  bool covered = true;
  {
    std::vector<OpId> ordered; budget_.Array(ordered, roots.size());
    budget_.Step(roots.size()); std::copy(roots.begin(), roots.end(), ordered.begin());
    for (const auto root : ordered) {
      budget_.Step(); if (root.value >= events_.size()) covered = false;
    }
    if (covered) {
      std::sort(ordered.begin(), ordered.end(), [&](OpId a, OpId b) {
        budget_.Step(); return events_[a.value].ownership_begin < events_[b.value].ownership_begin;
      });
      std::size_t remaining = prefix_[range.end] - prefix_[range.begin];
      std::size_t previous_end = 0;
      for (const auto root : ordered) {
        budget_.Step(); const auto& events = events_[root.value];
        // Counts alone would accept overlap plus a missing event. Ownership
        // intervals also reject duplicates, even through intermediate phis.
        if (events.ownership_begin < previous_end || !events.count || events.first < range.begin || events.last >= range.end || events.count > remaining) {
          covered = false; break;
        }
        previous_end = events.ownership_end; remaining -= events.count;
      }
      covered &= remaining == 0;
    }
  }
  budget_.Release(budget_.ActiveBytes() - retained);
  return covered;
}
}  // namespace abcd::source
