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
LiteralArmIndex::LiteralArmIndex(const ValueProgram& graph, const EvaluationPlan& plan) : graph_(graph), plan_(plan) {
  if (!plan.literals) throw LiteralEventError::kCorrespondence;
  view_ = BuildLiteralEventView(graph, plan);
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
            availability_.owned = std::move(flow.dominators);
          }
        },
        checked);
  };
  if (graph.phases.empty()) {
    accept_flow(VerifyValueFlow(graph));
  } else if (const auto* dominators = PhasedAvailabilityScope::Dominators(graph)) {
    // All arm queries stay inside the availability scope of this immutable
    // revision. Coverage, exit identity and catch state still have their own checks.
    availability_.borrowed = dominators;
  } else {
    accept_flow(VerifyPhasedValueFlow(graph));
  }
  const auto& dominators = *availability_.Get();
  counts_.resize(graph.ops.size()); first_.resize(graph.ops.size() + 1);
  cursor_.resize(graph.ops.size()); external_.resize(graph.ops.size());
  escaped_.resize(graph.ops.size()); cached_.resize(graph.ops.size());
  prefix_.resize(graph.blocks.size() + 2); blocks_.resize(graph.blocks.size() + 1);
  indegree_.resize(graph.blocks.size());
  queue_.resize(graph.blocks.size());
  if (!graph.phases.empty()) {
    phases_.emplace(graph, plan);
  }
  std::size_t total = 0;
  for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
    // Count every literal member in both sides of the coverage equation.
    if (const auto& event = view_.events[i]) {
      ++counts_[event->allocation.value];
      ++total;
    }
    if (CoverageEvent(OpId{i})) ++prefix_[dominators.nodes[graph.ops[i].block.value].begin + 1];
  }
  for (std::size_t i = 0; i < graph.blocks.size(); ++i) {
    const auto begin = dominators.nodes[i].begin;
    if (begin) blocks_[begin] = WorkBlockId{static_cast<std::uint32_t>(i)};
  }
  for (std::size_t i = 1; i < prefix_.size(); ++i) { prefix_[i] += prefix_[i - 1]; }
  for (std::size_t i = 0; i < counts_.size(); ++i) {
    first_[i + 1] = first_[i] + counts_[i]; cursor_[i] = first_[i];
  }
  members_.resize(total);
  for (std::size_t i = 0; i < view_.events.size(); ++i) {
    if (view_.events[i])
      members_[cursor_[view_.events[i]->allocation.value]++] = OpId{static_cast<std::uint32_t>(i)};
  }
  // The only external observation must be this original phi edge. LiteralPlan
  // separately proves nested use identities, no escape and definition order.
  const auto observe = [&](OpId root, UseId occurrence) {
    auto& previous = external_[root.value];
    if (previous && *previous != occurrence) escaped_[root.value] = 1;
    previous = occurrence;
  };
  for (std::size_t i = 0; i < graph.uses.size(); ++i) {
    const auto& use = graph.uses[i];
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
    observe(root, UseId{static_cast<std::uint32_t>(i)});
  }
  if (plan.for_of) for (const auto& output : plan.for_of->outputs) {
    // A native completion can read the value independently of the surviving
    // phi edge, even if its physical transport was removed from source.
    const auto operand = ResolveEvaluationOperand(plan, ValueOperand{output.value});
    const auto* value = std::get_if<ValueId>(&operand);
    const auto* origin = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
    if (origin && counts_[origin->op.value]) observe(origin->op, output.occurrence);
  }
}
bool LiteralArmIndex::CoverageEvent(OpId id) const {
  if (view_.events[id.value]) return true;
  const auto& op = graph_.ops[id.value];
  const auto kind = plan_.operations[id.value].kind;
  // Pure loop transports retain their independently checked control edges.
  return op.life == ValueLife::kLive && !ControlOnly(op) &&
      kind != EvaluationKind::kAlias && kind != EvaluationKind::kElidedPure &&
      !IsForOfTransport(graph_, plan_, id) && !IsForInTransport(graph_, plan_, id);
}
LiteralArmResult LiteralArmIndex::Prove(EdgeId entry, UseId phi) {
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
  auto completion = start;
  const auto* array = phases_ ? ArrayLiteralFor(plan_, root) : nullptr;
  if (array && array->selected_inputs) {
    // Composition replays every event and selected input from the allocation
    // to the final step. This proof owns the rest of the arm, where moving the
    // array to its phi use must cross no other source event or exceptional save.
    const auto& steps = ArrayInitializations(plan_)->steps;
    if (!array->count || array->first > steps.size() || array->count > steps.size() - array->first)
      return LiteralArmError::kCorrespondence;
    const auto& final = graph_.ops[steps[array->first + array->count - 1].operation.value];
    completion = final.block;
    const auto suffix = dominators.nodes[completion.value];
    if (!inside(completion) || !dominators.Dominates({completion.value}, {tail.value})) return LiteralArmError::kOrder;
    if (prefix_[suffix.end] != prefix_[suffix.begin + 1]) return LiteralArmError::kCoverage;
    const auto& block = graph_.blocks[completion.value];
    for (auto i = final.order + 1; i < block.op_count; ++i) {
      if (CoverageEvent({block.first_op.value + i})) return LiteralArmError::kCoverage;
    }
  } else if (prefix_[range.end] - prefix_[range.begin] != counts_[root.value]) {
    return LiteralArmError::kCoverage;
  }
  std::optional<OpId> thrower;
  for (auto i = first_[root.value]; i < first_[root.value + 1]; ++i) {
    const auto id = members_[i]; const auto& op = graph_.ops[id.value];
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
        if (!valid) return LiteralArmError::kCatchState;
        thrower = id;
      } else if (graph_.exceptional_exits[*event.exception_exit].handler)
        return LiteralArmError::kCatchState;
    }
  }
  const auto suffix = dominators.nodes[completion.value];
  const auto completes = [&](WorkBlockId id) {
    return dominators.Dominates({completion.value}, {id.value});
  };
  // Coverage seals the relevant events. Kahn on the dominated range proves
  // no re-entry or cycle and one original normal exit. For a composed array,
  // two completion ranges cannot nest because one would contain the other's
  // final array event and fail the suffix census above.
  for (auto p = suffix.begin; p < suffix.end; ++p) { indegree_[blocks_[p].value] = 0; }
  for (auto p = suffix.begin; p < suffix.end; ++p) {
    const auto& block = graph_.blocks[blocks_[p].value];
    if (!block.edge_count) return LiteralArmError::kCoverage;
    for (std::uint32_t e = 0; e < block.edge_count; ++e) {
      const EdgeId id{block.first_edge.value + e}; const auto& edge = graph_.edges[id.value];
      if (edge.kind == FlowEdgeKind::kException) {
        if (completes(edge.target)) return LiteralArmError::kCatchState;
        continue;
      }
      if (completes(edge.target)) ++indegree_[edge.target.value];
      else if (id != *exit) return LiteralArmError::kCoverage;
    }
  }
  std::size_t begin = 0, end = 0;
  for (auto p = suffix.begin; p < suffix.end; ++p) {
    const auto b = blocks_[p]; if (!indegree_[b.value]) queue_[end++] = b;
  }
  while (begin < end) {
    const auto& block = graph_.blocks[queue_[begin++].value];
    for (std::uint32_t e = 0; e < block.edge_count; ++e) {
      const auto& edge = graph_.edges[block.first_edge.value + e];
      if (edge.kind != FlowEdgeKind::kException && completes(edge.target) &&
          --indegree_[edge.target.value] == 0) queue_[end++] = edge.target;
    }
  }
  if (end != suffix.end - suffix.begin) return LiteralArmError::kOrder;
  return LiteralArmView{root, *graph_.ops[root.value].result, entry, *exit, phi, counts_[root.value]};
}
void LiteralArmIndex::Verify(const LiteralArmView& supplied) {
  LiteralArmIndex independent(graph_, plan_);
  const auto derived = independent.Prove(supplied.entry, supplied.phi);
  const auto* expected = std::get_if<LiteralArmView>(&derived);
  if (!expected || *expected != supplied) throw LiteralEventError::kCorrespondence;
}

std::vector<std::optional<UseId>> IndexLiteralArmInputs(
    const ValueProgram& graph, const EvaluationPlan& plan) {
  std::vector<std::optional<UseId>> result;
  if (graph.phases.empty() || !plan.literals || !plan.phis) return result;
  // A private construction's only observation is its original phi edge.
  // That ownership is independent of how the merged value is later consumed.
  // Prove every candidate with the shared identity, coverage, order and catch
  // index; ordinary selection/consumer proofs still decide source placement.
  std::vector<std::optional<EdgeId>> entries;
  entries.resize(graph.blocks.size());
  for (std::size_t e = 0; e < graph.edges.size(); ++e) {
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
    const auto& use = graph.uses[u];
    const auto* merged = std::get_if<ValueId>(&use.owner);
    if (!merged || use.life != ValueLife::kLive ||
        use.role != OperandRole::kPhiInput)
      continue;
    const auto p = producer(use.operand);
    if (!p) continue;
    const auto entry = entries[graph.ops[p->value].block.value];
    if (!entry) continue;
    if (!proof) proof.emplace(graph, plan);
    const auto checked =
        proof->Prove(*entry, UseId{static_cast<std::uint32_t>(u)});
    if (std::holds_alternative<LiteralArmView>(checked)) {
      if (result.empty()) result.resize(graph.ops.size());
      result[p->value] = UseId{static_cast<std::uint32_t>(u)};
    }
  }
  return result;
}
}  // namespace abcd::source
