// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "literal_arm_view.h"

#include "evaluation_aliases.h"
#include "for_in_evaluation.h"
#include "for_of_evaluation.h"

namespace abcd::source {
namespace {
using namespace analysis;
bool ControlOnly(const ValueOp& op) {
  const auto shape = DescribeEvaluation(op.operation);
  return shape && shape->control != ControlEvaluation::kNone &&
         op.normal == LanguageEffect::kNone &&
         op.before_throw == LanguageEffect::kNone &&
         op.exceptional == ExceptionalCompletion::kImpossible &&
         (std::holds_alternative<ValueNop>(op.operation) ||
          std::holds_alternative<ValueJump>(op.operation) ||
          std::holds_alternative<ValueBranch>(op.operation));
}
}
LiteralArmIndex::LiteralArmIndex(const ValueProgram& graph, const EvaluationPlan& plan,
    TreeCheckBudget& budget) : graph_(graph), plan_(plan), budget_(budget) {
  if (!plan.literals) throw LiteralEventError::kCorrespondence;
  view_ = BuildLiteralEventView(graph, plan, budget);
  const auto accept_flow = [&](auto checked) {
    if (const auto* error = std::get_if<ValueAvailabilityError>(&checked)) {
      if (*error == ValueAvailabilityError::kResourceLimit)
        throw TreeStructureError::kResourceLimit;
      if (*error == ValueAvailabilityError::kWorkLimit)
        throw TreeStructureError::kWorkLimit;
      throw LiteralEventError::kCorrespondence;
    }
    std::visit(
        [&](auto& flow) {
          using T = std::decay_t<decltype(flow)>;
          if constexpr (!std::is_same_v<T, ValueAvailabilityError>) {
            budget.Admit(flow.allocated_bytes, 1);
            budget.Step(flow.work);
            availability_.owned = std::move(flow.dominators);
          }
        },
        checked);
  };
  if (graph.phases.empty()) {
    accept_flow(VerifyValueFlow(graph, budget.Remaining()));
  } else if (const auto* dominators = PhasedAvailabilityScope::Dominators(graph)) {
    // All arm queries stay inside the availability scope of this immutable
    // revision. Coverage, exit identity and catch state still have their own checks.
    budget.Step();
    availability_.borrowed = dominators;
  } else {
    accept_flow(VerifyPhasedValueFlow(graph, budget.Remaining()));
  }
  const auto& dominators = *availability_.Get();
  budget.Array(counts_, graph.ops.size()); budget.Array(first_, graph.ops.size() + 1);
  budget.Array(cursor_, graph.ops.size()); budget.Array(external_, graph.ops.size());
  budget.Array(escaped_, graph.ops.size()); budget.Array(cached_, graph.ops.size());
  budget.Array(prefix_, graph.blocks.size() + 2); budget.Array(blocks_, graph.blocks.size() + 1);
  budget.Array(indegree_, graph.blocks.size());
  budget.Array(queue_, graph.blocks.size());
  if (!graph.phases.empty()) {
    phase_budget_.emplace(budget.Remaining());
    phases_.emplace(graph, plan, *phase_budget_);
    budget.Admit(phase_budget_->Cost().bytes, 1);
    accounted_work_ = phase_budget_->Cost().work;
    budget.Step(accounted_work_);
  }
  std::size_t total = 0;
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    budget.Step();
    const auto& op = graph.ops[i];
    // Count every literal member in both sides of the coverage equation.
    if (const auto& event = view_.events[i]) {
      ++counts_[event->allocation.value];
      ++total;
      ++prefix_[dominators.nodes[op.block.value].begin + 1];
      continue;
    }
    const OpId id{static_cast<std::uint32_t>(i)};
    // The loop plan already owns its pure copies. Their edges and any
    // completion payloads remain subject to independent control checks.
    if (op.life == ValueLife::kLive && !ControlOnly(op) &&
        plan.operations[i].kind != EvaluationKind::kAlias &&
        plan.operations[i].kind != EvaluationKind::kElidedPure &&
        !IsForOfTransport(graph, plan, id) && !IsForInTransport(graph, plan, id))
      ++prefix_[dominators.nodes[op.block.value].begin + 1];
  }
  for (std::size_t i = 0; i < graph.blocks.size(); ++i) {
    budget.Step(); const auto begin = dominators.nodes[i].begin;
    if (begin) blocks_[begin] = WorkBlockId{static_cast<std::uint32_t>(i)};
  }
  for (std::size_t i = 1; i < prefix_.size(); ++i) { budget.Step(); prefix_[i] += prefix_[i - 1]; }
  for (std::size_t i = 0; i < counts_.size(); ++i) {
    budget.Step(); first_[i + 1] = first_[i] + counts_[i]; cursor_[i] = first_[i];
  }
  budget.Array(members_, total);
  for (std::size_t i = 0; i < view_.events.size(); ++i) {
    budget.Step(); if (view_.events[i])
      members_[cursor_[view_.events[i]->allocation.value]++] = OpId{static_cast<std::uint32_t>(i)};
  }
  // The only external observation must be this original phi edge. LiteralPlan
  // separately proves nested use identities, no escape and definition order.
  for (std::size_t i = 0; i < graph.uses.size(); ++i) {
    budget.Step(); const auto& use = graph.uses[i];
    if (use.life != ValueLife::kLive || IsIdentityPhiInput(plan, use)) continue;
    if (const auto* owner = std::get_if<OpId>(&use.owner)) {
      if (graph.ops[owner->value].life != ValueLife::kLive ||
          plan.operations[owner->value].kind == EvaluationKind::kAlias ||
          plan.operations[owner->value].kind == EvaluationKind::kElidedPure) continue;
    }
    const auto operand = ResolveEvaluationOperand(plan, use.operand);
    const auto* value = std::get_if<ValueId>(&operand);
    const auto* origin = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
    if (!origin || !counts_[origin->op.value]) continue;
    const auto root = origin->op;
    if (const auto* owner = std::get_if<OpId>(&use.owner);
        owner && view_.events[owner->value] && view_.events[owner->value]->allocation == root) continue;
    if (external_[root.value]) escaped_[root.value] = 1;
    external_[root.value] = UseId{static_cast<std::uint32_t>(i)};
  }
}
LiteralArmResult LiteralArmIndex::Prove(EdgeId entry, UseId phi) {
  budget_.Step();
  if (entry.value >= graph_.edges.size() || phi.value >= graph_.uses.size()) return LiteralArmError::kCorrespondence;
  if (graph_.edges[entry.value].kind == FlowEdgeKind::kException) return LiteralArmError::kCorrespondence;
  const auto operand = ResolveEvaluationOperand(plan_, graph_.uses[phi.value].operand);
  const auto* value = std::get_if<ValueId>(&operand);
  const auto* origin = value ? std::get_if<OpResult>(&graph_.values[value->value].origin) : nullptr;
  if (!origin || !counts_[origin->op.value]) return LiteralArmError::kCoverage;
  const auto root = origin->op;
  if (escaped_[root.value] || external_[root.value] != phi) return LiteralArmError::kEscape;
  // One source occurrence has one entry block. Parallel predecessors reuse
  // the block's proof while keeping the original edge for the caller.
  if (cached_[root.value]) {
    const auto* old = std::get_if<LiteralArmView>(&*cached_[root.value]);
    if (!old) return *cached_[root.value];
    if (graph_.edges[old->entry.value].target != graph_.edges[entry.value].target)
      return LiteralArmError::kCorrespondence;
    auto proof = *old;
    proof.entry = entry;
    return proof;
  }
  auto result = Derive(root, entry, phi); cached_[root.value] = result; return result;
}
LiteralArmResult LiteralArmIndex::Derive(OpId root, EdgeId entry, UseId phi) {
  const auto& occurrence = graph_.uses[phi.value];
  const auto* merged = std::get_if<ValueId>(&occurrence.owner);
  const auto* exit = occurrence.incoming ? std::get_if<EdgeId>(&*occurrence.incoming) : nullptr;
  if (!merged || !exit || occurrence.role != OperandRole::kPhiInput ||
      exit->value >= graph_.edges.size()) return LiteralArmError::kCorrespondence;
  const auto start = graph_.edges[entry.value].target;
  const auto tail = graph_.edges[exit->value].source;
  const auto join = graph_.edges[exit->value].target;
  const auto& dominators = *availability_.Get();
  const auto range = dominators.nodes[start.value];
  const auto inside = [&](WorkBlockId block) {
    return dominators.Dominates({start.value}, {block.value});
  };
  // Incoming predicates may share one entry block. Dominance seals every
  // interior block and the caller still proves which predicates enter it.
  if (!range.begin || !inside(tail) || inside(join)) return LiteralArmError::kCoverage;
  if (prefix_[range.end] - prefix_[range.begin] != counts_[root.value]) return LiteralArmError::kCoverage;
  std::optional<OpId> thrower;
  for (auto i = first_[root.value]; i < first_[root.value + 1]; ++i) {
    budget_.Step(); const auto id = members_[i]; const auto& op = graph_.ops[id.value];
    if (!inside(op.block) || !dominators.Dominates({op.block.value}, {tail.value})) return LiteralArmError::kOrder;
    const auto& event = *view_.events[id.value];
    if (event.commit &&
        !dominators.Dominates({event.commit->value}, {tail.value}))
      return LiteralArmError::kOrder;
    if (event.exception_exit) {
      if (phases_) {
        // The original domain needs separate Before saves. Uniform staging
        // can share one only when every throw in this arm has the same state.
        // The enclosing expression must still prove where that save runs.
        const bool valid = !phases_->NeedsLocalStage(id) &&
            (!thrower || phases_->SameCatch(id, *thrower));
        budget_.Step(phase_budget_->Cost().work - accounted_work_);
        accounted_work_ = phase_budget_->Cost().work;
        if (!valid) return LiteralArmError::kCatchState;
        thrower = id;
      } else if (graph_.exceptional_exits[*event.exception_exit].handler)
        return LiteralArmError::kCatchState;
    }
  }
  // Coverage equality plus membership above proves no foreign operation is
  // absorbed. Kahn on this disjoint dominated range proves no re-entry/cycle;
  // every normal path exits on the ORIGINAL phi edge. No layout/PC condition.
  for (auto p = range.begin; p < range.end; ++p) { budget_.Step(); indegree_[blocks_[p].value] = 0; }
  for (auto p = range.begin; p < range.end; ++p) {
    budget_.Step(); const auto& block = graph_.blocks[blocks_[p].value];
    if (!block.edge_count) return LiteralArmError::kCoverage;
    for (std::uint32_t e = 0; e < block.edge_count; ++e) {
      budget_.Step(); const EdgeId id{block.first_edge.value + e}; const auto& edge = graph_.edges[id.value];
      if (edge.kind == FlowEdgeKind::kException) {
        if (inside(edge.target)) return LiteralArmError::kCatchState;
        continue;
      }
      if (inside(edge.target)) ++indegree_[edge.target.value];
      else if (id != *exit) return LiteralArmError::kCoverage;
    }
  }
  std::size_t begin = 0, end = 0;
  for (auto p = range.begin; p < range.end; ++p) {
    budget_.Step(); const auto b = blocks_[p]; if (!indegree_[b.value]) queue_[end++] = b;
  }
  while (begin < end) {
    budget_.Step(); const auto& block = graph_.blocks[queue_[begin++].value];
    for (std::uint32_t e = 0; e < block.edge_count; ++e) {
      budget_.Step();
      const auto& edge = graph_.edges[block.first_edge.value + e];
      if (edge.kind != FlowEdgeKind::kException && inside(edge.target) &&
          --indegree_[edge.target.value] == 0) queue_[end++] = edge.target;
    }
  }
  if (end != range.end - range.begin) return LiteralArmError::kOrder;
  return LiteralArmView{root, *graph_.ops[root.value].result, entry, *exit, phi, counts_[root.value]};
}
void LiteralArmIndex::Verify(const LiteralArmView& supplied) {
  LiteralArmIndex independent(graph_, plan_, budget_);
  const auto derived = independent.Prove(supplied.entry, supplied.phi);
  const auto* expected = std::get_if<LiteralArmView>(&derived);
  if (!expected || *expected != supplied) throw LiteralEventError::kCorrespondence;
}

std::vector<std::optional<UseId>> IndexLiteralArmInputs(
    const ValueProgram& graph, const EvaluationPlan& plan,
    TreeCheckBudget& budget) {
  std::vector<std::optional<UseId>> result;
  if (graph.phases.empty() || !plan.literals || !plan.phis) return result;
  // A private construction's only observation is its original phi edge.
  // That ownership is independent of how the merged value is later consumed.
  // Prove every candidate with the shared identity, coverage, order and catch
  // index; ordinary selection/consumer proofs still decide source placement.
  std::vector<std::optional<EdgeId>> entries;
  budget.Array(entries, graph.blocks.size());
  for (std::size_t e = 0; e < graph.edges.size(); ++e) {
    budget.Step();
    const auto& edge = graph.edges[e];
    if (edge.kind != FlowEdgeKind::kException)
      entries[edge.target.value] = EdgeId{static_cast<std::uint32_t>(e)};
  }
  const auto producer =
      [&](const ValueOperand& operand) -> std::optional<OpId> {
    const auto resolved = ResolveEvaluationOperand(plan, operand);
    const auto* v = std::get_if<ValueId>(&resolved);
    const auto* r =
        v ? std::get_if<OpResult>(&graph.values[v->value].origin) : nullptr;
    return r ? std::optional{r->op} : std::nullopt;
  };
  std::optional<LiteralArmIndex> proof;
  for (std::size_t u = 0; u < graph.uses.size(); ++u) {
    budget.Step();
    const auto& use = graph.uses[u];
    const auto* merged = std::get_if<ValueId>(&use.owner);
    if (!merged || use.life != ValueLife::kLive ||
        use.role != OperandRole::kPhiInput)
      continue;
    const auto p = producer(use.operand);
    if (!p) continue;
    const auto entry = entries[graph.ops[p->value].block.value];
    if (!entry) continue;
    if (!proof) proof.emplace(graph, plan, budget);
    const auto checked =
        proof->Prove(*entry, UseId{static_cast<std::uint32_t>(u)});
    if (std::holds_alternative<LiteralArmView>(checked)) {
      if (result.empty()) budget.Array(result, graph.ops.size());
      result[p->value] = UseId{static_cast<std::uint32_t>(u)};
    }
  }
  return result;
}
}  // namespace abcd::source
