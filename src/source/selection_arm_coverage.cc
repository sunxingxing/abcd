#include "selection_arm_coverage.h"
#include "evaluation_aliases.h"
#include "cell_evaluation.h"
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
        totals[i] = {1, point, point, false}; ++prefix_[point + 1];
      }
      // Any verified expression yielding this phi input can own an arm.
      // Coverage counts its full native operand forest against the dominated
      // region; the producer's operation kind is not a syntax admission list.
      totals[i].native = placement.kind == EvaluationKind::kPhiInput &&
          op.result && graph.values[op.result->value].domain.IsLanguage();
      switch (placement.kind) {
        case EvaluationKind::kInline: case EvaluationKind::kPhiInput:
        case EvaluationKind::kPredicateSnapshot: case EvaluationKind::kLogicalLeft:
        case EvaluationKind::kNestedLiteral:
          if (placement.consumer) attach(OpId{static_cast<std::uint32_t>(i)}, *placement.consumer);
          break;
        default: break;
      }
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
      for (const auto& condition : region.conditions) {
        budget.Step(); parents[condition.branch.value] = region.merged;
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
    for (std::size_t i = 0; i < events_.size(); ++i) { budget.Step(); events_[i] = totals[i]; }
  }
  budget.Release(budget.ActiveBytes() - retained);
  for (std::size_t i = 1; i < prefix_.size(); ++i) { budget.Step(); prefix_[i] += prefix_[i - 1]; }
  for (const auto& edge : graph.edges) {
    budget.Step(); if (edge.kind != FlowEdgeKind::kException) ++incoming_[edge.target.value];
  }
}
bool SelectionArmCoverage::Covers(EdgeId entry, OpId root) const {
  budget_.Step();
  if (entry.value >= graph_.edges.size() || root.value >= events_.size() ||
      graph_.edges[entry.value].kind == FlowEdgeKind::kException) return false;
  const auto start = graph_.edges[entry.value].target;
  const auto range = dominators_.nodes[start.value]; const auto& events = events_[root.value];
  return events.native && incoming_[start.value] == 1 && range.begin && events.first && events.last &&
      *events.first >= range.begin && *events.last < range.end &&
      events.count == prefix_[range.end] - prefix_[range.begin];
}
}  // namespace abcd::source
