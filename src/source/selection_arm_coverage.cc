#include "selection_arm_coverage.h"
#include "assignment_values.h"
#include "evaluation_aliases.h"
#include "cell_evaluation.h"
#include "module_evaluation.h"
#include "tree_checks.h"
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
  RequireTree(graph.phases.empty(), TreeStructureError::kOwnership);
  auto checked = VerifyValueFlow(graph, budget.Remaining());
  if (const auto* error = std::get_if<ValueAvailabilityError>(&checked)) {
    if (*error == ValueAvailabilityError::kWorkLimit) throw TreeStructureError::kWorkLimit;
    if (*error == ValueAvailabilityError::kResourceLimit) throw TreeStructureError::kResourceLimit;
    throw TreeStructureError::kOwnership;
  }
  std::visit([&](auto& flow) {
    using T = std::decay_t<decltype(flow)>;
    if constexpr (!std::is_same_v<T, ValueAvailabilityError>) {
      budget.Admit(flow.allocated_bytes, 1); budget.Step(flow.work);
      dominators_ = std::move(flow.dominators);
    }
  }, checked);
  budget.Array(events_, graph.ops.size());
  budget.Array(prefix_, graph.blocks.size() + 2);
  budget.Array(incoming_, graph.blocks.size());
  const auto retained = budget.ActiveBytes();
  {
    const auto indexed = IndexModuleEvaluations(graph, plan.modules, budget.Remaining());
    const auto* modules = std::get_if<ModuleEvaluationIndex>(&indexed);
    if (!modules) {
      const auto error = std::get<EvaluationFailure>(indexed);
      if (error == EvaluationError::kWorkLimit) throw TreeStructureError::kWorkLimit;
      if (error == EvaluationError::kResourceLimit) throw TreeStructureError::kResourceLimit;
      throw TreeStructureError::kOwnership;
    }
    budget.Admit(modules->allocated_bytes, 1); budget.Step(modules->work);
    // Op and phi nodes are distinct identities. Original incoming uses connect
    // to the phi, never directly to the op that eventually consumes its value.
    using Node = std::variant<OpId, ValueId>;
    enum class Visit : std::uint8_t { kUnseen, kActive, kDone };
    const auto count = graph.ops.size() + graph.values.size();
    std::vector<std::optional<Node>> parents;
    std::vector<Events> totals;
    std::vector<Visit> states;
    std::vector<std::size_t> path, order;
    budget.Array(parents, count); budget.Array(totals, count); budget.Array(states, count);
    budget.Array(path, count); budget.Array(order, count);
    const auto slot = [&](const Node& node) -> std::size_t {
      if (const auto* op = std::get_if<OpId>(&node)) return op->value;
      return graph.ops.size() + std::get<ValueId>(node).value;
    };
    const auto attach = [&](Node node, UseId use) {
      RequireTree(use.value < graph.uses.size(), TreeStructureError::kOwnership);
      parents[slot(node)] = graph.uses[use.value].owner;
    };
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      budget.Step(); const auto& op = graph.ops[i]; const auto& placement = plan.operations[i];
      if (op.life != ValueLife::kLive || placement.kind == EvaluationKind::kAlias ||
          placement.kind == EvaluationKind::kElidedPure) continue;
      // Initialization discharges this guard, not its ordered lexical read.
      // The caller still owes the enclosing capture/activation proof.
      if (plan.cells && IsInitializedCellGuard(graph, *plan.cells, OpId{static_cast<std::uint32_t>(i)})) continue;
      if (!ControlOnly(op)) {
        const auto point = dominators_.nodes[op.block.value].begin;
        totals[i] = {1, point, point, false, true}; ++prefix_[point + 1];
      }
      // A module guard remains an event owned by its verified read. Counting
      // it as an unrelated root loses an otherwise closed operand forest;
      // dropping it would lose the guard's exceptional obligation. The common
      // module index validates the original pair before this ownership edge.
      if (placement.kind == EvaluationKind::kModuleGuard && !modules->peers.empty() && modules->peers[i])
        parents[i] = *modules->peers[i];
      // Any verified expression yielding this phi input can own an arm.
      // Coverage counts its full native operand forest against the dominated
      // region; the producer's operation kind is not a syntax admission list.
      const bool assignment = placement.consumer && AssignmentProducer(plan, *placement.consumer) == OpId{static_cast<std::uint32_t>(i)};
      totals[i].native = placement.kind == EvaluationKind::kPhiInput &&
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
    }
    if (plan.literals) for (const auto& object : plan.literals->objects) {
      budget.Step(); const auto allocation = object.allocation;
      const bool projected = !plan.logical_objects.empty() && plan.logical_objects[allocation.value];
      const auto kind = plan.operations[allocation.value].kind;
      totals[allocation.value].native = (object.form == LiteralForm::kExpression || projected) &&
          (kind == EvaluationKind::kInline || kind == EvaluationKind::kPhiInput || kind == EvaluationKind::kNestedLiteral);
      for (std::size_t d = 0; d < object.count; ++d) {
        budget.Step(); const auto field = plan.literals->definitions[object.first + d];
        if (plan.operations[field.value].kind == EvaluationKind::kInitializer)
          parents[field.value] = allocation;
      }
    }
    // The array proof owns the original spread, writes and private cursor
    // steps. Their operand placements above already lead to those steps.
    if (const auto* arrays = ArrayInitializations(plan)) for (const auto& array : arrays->arrays) {
      budget.Step();
      for (std::size_t i = 0; i < array.count; ++i) {
        budget.Step(); parents[arrays->steps[array.first + i].operation.value] = array.allocation;
      }
    }
    // A published selection owns its structured child selections as well as
    // flat decision predicates. A same-phi child needs no separate native phi
    // marker; prefix_parent only orders proofs and grants no such ownership.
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
      parents[region.branch.value] = region.merged;
      for (const auto effect : region.arm_effects) {
        budget.Step(); RequireTree(!parents[effect.value], TreeStructureError::kOwnership);
        parents[effect.value] = region.merged;
      }
      for (const auto& condition : region.conditions) {
        budget.Step(); parents[condition.branch.value] = region.merged;
      }
      for (const auto& prefix : region.original_condition_prefixes) {
        budget.Step(); RequireTree(!parents[prefix.operation.value], TreeStructureError::kOwnership);
        parents[prefix.operation.value] = prefix.branch;
      }
      if (region.logical) for (const auto branch : region.logical->shared_branches) {
        budget.Step(); parents[branch.value] = region.merged;
      }
    }
    // Parent-first ordering detects cycles once, then a single reverse pass
    // accumulates every descendant at all ancestors without per-root traversal.
    std::size_t ordered = 0;
    for (std::size_t i = 0; i < count; ++i) {
      budget.Step(); if (states[i] != Visit::kUnseen) continue;
      auto at = i; std::size_t depth = 0;
      while (states[at] == Visit::kUnseen) {
        budget.Step(); states[at] = Visit::kActive; path[depth++] = at;
        if (!parents[at]) break;
        at = slot(*parents[at]);
        RequireTree(at < count, TreeStructureError::kOwnership);
      }
      RequireTree(!parents[at] || states[at] == Visit::kDone, TreeStructureError::kOwnership);
      while (depth) { budget.Step(); at = path[--depth]; states[at] = Visit::kDone; order[ordered++] = at; }
    }
    for (auto n = ordered; n; --n) {
      budget.Step(); const auto at = order[n - 1]; if (!parents[at]) continue;
      auto& parent = totals[slot(*parents[at])]; const auto& child = totals[at];
      parent.count += child.count;
      if (child.first) parent.first = parent.first ? std::min(*parent.first, *child.first) : child.first;
      if (child.last) parent.last = parent.last ? std::max(*parent.last, *child.last) : child.last;
    }
    // Euler intervals on the same ownership forest distinguish disjoint
    // subtrees from overlapping ancestors without per-candidate parent walks.
    // Phi nodes participate even though they have no instruction event.
    std::vector<std::optional<std::size_t>> heads, next;
    budget.Array(heads, count); budget.Array(next, count);
    for (std::size_t i = 0; i < count; ++i) {
      budget.Step(); if (!parents[i]) continue;
      const auto parent = slot(*parents[i]); next[i] = heads[parent]; heads[parent] = i;
    }
    std::size_t point = 0;
    for (std::size_t i = 0; i < count; ++i) {
      budget.Step(); if (parents[i]) continue;
      std::size_t depth = 1; path[0] = i; totals[i].ownership_begin = point++;
      while (depth) {
        budget.Step(); const auto at = path[depth - 1];
        if (heads[at]) {
          const auto child = *heads[at]; heads[at] = next[child];
          totals[child].ownership_begin = point++; path[depth++] = child;
        } else { totals[at].ownership_end = point; --depth; }
      }
    }
    RequireTree(point == count, TreeStructureError::kOwnership);
    for (std::size_t i = 0; i < events_.size(); ++i) { budget.Step(); events_[i] = totals[i]; }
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
    const auto point = events_[i].ownership_begin;
    range.first = std::min(range.first, point);
    range.end = std::max(range.end, point + 1);
  }
  const auto retained = budget_.ActiveBytes();
  {
    std::vector<WorkBlockId> order;
    budget_.Array(order, dominators_.nodes.size());
    std::size_t reachable = 0;
    for (std::uint32_t i = 0; i < dominators_.nodes.size(); ++i) {
      budget_.Step();
      const auto point = dominators_.nodes[i].begin;
      if (!point) continue;
      order[point - 1] = WorkBlockId{i};
      ++reachable;
    }
    while (reachable) {
      budget_.Step();
      const auto id = order[--reachable];
      const auto parent = dominators_.nodes[id.value].parent;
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
  if (root.value >= events_.size() || continuation.value >= dominators_.nodes.size() ||
      entry.value >= graph_.edges.size()) return false;
  const auto& event = events_[root.value];
  if (!event.native) return false;
  if (CoversRegion(continuation, std::span{&root, 1})) return true;
  const auto arm = graph_.edges[entry.value].target;
  const auto& scope = dominators_.nodes[arm.value];
  const auto& suffix = dominators_.nodes[continuation.value];
  if (!event.first || !event.last || !scope.begin ||
      *event.first < scope.begin || *event.last >= scope.end ||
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
bool SelectionArmCoverage::Owns(OpId root, OpId operation) const {
  budget_.Step();
  const auto& owner = events_[root.value];
  const auto child = events_[operation.value].ownership_begin;
  return owner.ownership_begin <= child && child < owner.ownership_end;
}
bool SelectionArmCoverage::CoversRegion(WorkBlockId start, std::span<const OpId> roots) const {
  if (start.value >= graph_.blocks.size()) return false;
  const auto range = dominators_.nodes[start.value];
  if (!range.begin) return false;
  // The existing native-single-root path stays allocation-free.
  if (roots.size() == 1) {
    budget_.Step(); const auto root = roots.front();
    if (root.value >= events_.size()) return false;
    const auto& events = events_[root.value];
    return events.count && events.first && events.last &&
        *events.first >= range.begin && *events.last < range.end &&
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
        if (events.ownership_begin < previous_end || !events.count || !events.first || !events.last ||
            *events.first < range.begin || *events.last >= range.end || events.count > remaining) {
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
